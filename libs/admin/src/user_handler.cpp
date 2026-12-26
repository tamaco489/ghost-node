#include "ghost/admin/user_handler.hpp"

#include <chrono>
#include <cstdint>
#include <format>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "date_time.hpp"
#include "ghost/auth/auth.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/limited_item/user_status.hpp"
#include "ghost/login_bonus/state.hpp"
#include "ghost/present/presents.hpp"
#include "ghost/quest/progress.hpp"
#include "ghost/user/stamina.hpp"
#include "ghost/user/stamina_store.hpp"
#include "ghost/wallet/balance.hpp"
#include "limited_item_change.hpp"
#include "login_bonus_change.hpp"
#include "present_change.hpp"
#include "quest_change.hpp"

namespace ghost::admin {
namespace {

// 通貨の列 (wallets の bigint) の最大値 (約 9.2 * 10^18) よりずっと小さくし、
// 設定したあとに増えても、あふれない余裕を残す。
constexpr std::int64_t kMaxCurrency = 1'000'000'000'000'000;
// スタミナの列 (staminas.current の int) の最大値 (2'147'483'647) の半分より
// 小さくし、設定したあとに増えても、あふれない余裕を残す。
constexpr std::int64_t kMaxStaminaCurrent = 1'000'000'000;

// 値のない項目は変えない。
struct UserChange {
  std::optional<db::Timestamp> access_token_expires_at;
  std::optional<db::Timestamp> refresh_token_expires_at;
  wallet::BalanceChange balance;
  std::optional<user::StoredStamina> stamina;
  // 空なら、所持品をすべて消す
  std::optional<std::vector<inventory::NewSlot>> inventory;
  // 空なら、プレゼントをすべて消す
  std::optional<std::vector<present::NewPresent>> presents;
  std::optional<LoginBonusChange> bonus;
  std::optional<QuestChange> quest_in_progress;
  // ここにない限定アイテムは変えない
  std::vector<limited_item::UserStatus> limited_items;
  // 本文に書かれた、マスターにないもの (例: item 9999)
  std::optional<std::string> unknown_reference;
};

struct UserState {
  std::int64_t user_id;
  db::Timestamp access_token_expires_at;
  db::Timestamp refresh_token_expires_at;
  wallet::Balance balance;
  // 回復を計算しない、DB の値
  user::StoredStamina stamina;
  std::vector<inventory::Slot> inventory;
  std::vector<present::Present> presents;
  login_bonus::State bonus;
  std::optional<quest::Progress> quest_in_progress;
  // 予約済みか購入済みのものだけ
  std::vector<limited_item::UserStatus> limited_items;
};

using UserResult = std::variant<UserState, http::Error>;

// 数が正しいかを確かめる。マスターにないアイテムは、ユーザーがいない 404 を
// 先に返すため、ここでは誤りにしない。
std::optional<http::Error> check_slots(
    const std::vector<inventory::NewSlot>& slots, const master::Items& items) {
  std::set<std::int64_t> stacked;
  for (const inventory::NewSlot& slot : slots) {
    const master::Item* item = items.find(slot.item_id);
    if (item == nullptr) {
      continue;
    }
    const std::string name = "item " + std::to_string(slot.item_id);
    if (slot.quantity > item->max_stack) {
      return http::invalid_parameter("inventory: quantity of " + name +
                                     " must be at most " +
                                     std::to_string(item->max_stack));
    }
    if (item->max_stack > 1 && !stacked.insert(slot.item_id).second) {
      return http::invalid_parameter("inventory: " + name +
                                     " is stackable and must appear once");
    }
  }
  return std::nullopt;
}

// マスターにないアイテムかクエストを 1 つ、エラーの文章に入れる形で返す。
// なければ nullopt。
std::optional<std::string> find_unknown_reference(
    const UserChange& change, const master::Items& items,
    const master::Quests& quests) {
  if (change.inventory) {
    for (const inventory::NewSlot& slot : *change.inventory) {
      if (items.find(slot.item_id) == nullptr) {
        return "item " + std::to_string(slot.item_id);
      }
    }
  }
  if (change.presents) {
    for (const present::NewPresent& present : *change.presents) {
      const auto& item_id = present.reward.item_id;
      if (item_id && items.find(*item_id) == nullptr) {
        return "item " + std::to_string(*item_id);
      }
    }
  }
  if (change.quest_in_progress) {
    const auto& progress = change.quest_in_progress->progress;
    if (progress && quests.find(progress->quest_id) == nullptr) {
      return "quest " + std::to_string(progress->quest_id);
    }
  }
  return std::nullopt;
}

std::variant<UserChange, http::Error> parse_change(
    const std::string& text, const master::Items& items,
    const master::Quests& quests) {
  http::JsonBody body(text);
  const auto access_text = body.optional_string("access_token_expires_at");
  const auto refresh_text = body.optional_string("refresh_token_expires_at");
  wallet::BalanceChange balance;
  body.optional_object(
      "wallet", http::UnknownFields::kReject,
      [&balance](http::JsonBody& fields) {
        balance.paid_gems =
            fields.optional_integer("paid_gems", 0, kMaxCurrency);
        balance.free_gems =
            fields.optional_integer("free_gems", 0, kMaxCurrency);
        balance.coins = fields.optional_integer("coins", 0, kMaxCurrency);
      });
  std::int64_t stamina_current = 0;
  std::optional<std::string> stamina_text;
  body.optional_object(
      "stamina", http::UnknownFields::kReject, [&](http::JsonBody& fields) {
        stamina_current =
            fields.required_integer("current", 0, kMaxStaminaCurrent);
        stamina_text = fields.required_string("updated_at");
      });
  std::vector<inventory::NewSlot> slots;
  const bool has_inventory = body.optional_objects(
      "inventory", http::UnknownFields::kReject,
      [&slots](http::JsonBody& fields) {
        const auto item_id = fields.required_integer(
            "item_id", 1, std::numeric_limits<std::int64_t>::max());
        const auto quantity = fields.required_integer(
            "quantity", 1, std::numeric_limits<std::int32_t>::max());
        slots.push_back({.item_id = item_id,
                         .quantity = static_cast<std::int32_t>(quantity)});
      });
  const auto present_inputs = read_presents(body);
  const auto bonus_input = read_login_bonus(body);
  const auto quest_input = read_quest(body);
  const auto limited_item_inputs = read_limited_items(body);
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  if (auto error = check_slots(slots, items)) {
    return *std::move(error);
  }
  auto presents = to_new_presents(
      present_inputs.value_or(std::vector<PresentInput>()), items);
  if (auto* error = std::get_if<http::Error>(&presents)) {
    return std::move(*error);
  }
  auto bonus = to_login_bonus_change(bonus_input);
  if (auto* error = std::get_if<http::Error>(&bonus)) {
    return std::move(*error);
  }
  auto quest_in_progress = to_quest_change(quest_input);
  if (auto* error = std::get_if<http::Error>(&quest_in_progress)) {
    return std::move(*error);
  }
  auto limited_items = to_user_items(limited_item_inputs);
  if (auto* error = std::get_if<http::Error>(&limited_items)) {
    return std::move(*error);
  }
  auto access =
      parse_optional_date_time("access_token_expires_at", access_text);
  if (auto* error = std::get_if<http::Error>(&access)) {
    return std::move(*error);
  }
  auto refresh =
      parse_optional_date_time("refresh_token_expires_at", refresh_text);
  if (auto* error = std::get_if<http::Error>(&refresh)) {
    return std::move(*error);
  }
  auto stamina_time =
      parse_optional_date_time("stamina: updated_at", stamina_text);
  if (auto* error = std::get_if<http::Error>(&stamina_time)) {
    return std::move(*error);
  }

  UserChange change{.access_token_expires_at = std::get<0>(access),
                    .refresh_token_expires_at = std::get<0>(refresh),
                    .balance = balance,
                    .stamina = std::nullopt,
                    .inventory = std::nullopt,
                    .presents = std::nullopt,
                    .bonus = std::get<0>(bonus),
                    .quest_in_progress = std::get<0>(quest_in_progress),
                    .limited_items = std::get<0>(std::move(limited_items)),
                    .unknown_reference = std::nullopt};
  if (const auto& updated_at = std::get<0>(stamina_time)) {
    change.stamina = {.current = static_cast<std::int32_t>(stamina_current),
                      .updated_at = *updated_at};
  }
  if (has_inventory) {
    change.inventory = std::move(slots);
  }
  if (present_inputs) {
    change.presents = std::get<0>(std::move(presents));
  }
  change.unknown_reference = find_unknown_reference(change, items, quests);
  return change;
}

UserResult apply_change(db::Transaction& transaction, std::int64_t user_id,
                        const UserChange& change, const sim::Clock& clock) {
  // ロックの順番は、在庫の行、ユーザーの行。限定アイテムの購入とそろえる
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  const auto unknown_limited_item =
      limited_item::lock_stocks(transaction, change.limited_items);
  if (!auth::lock_user(transaction, user_id)) {
    return http::Error{
        .status = 404,
        .code = "user_not_found",
        .message = "user " + std::to_string(user_id) + " was not found"};
  }
  std::optional<login_bonus::State> bonus;
  if (change.bonus) {
    // 書かなかった項目は今の値で補うので、DB を読んでから確かめる
    auto changed = change_login_bonus(
        login_bonus::read_state(transaction, user_id), *change.bonus);
    if (auto* error = std::get_if<http::Error>(&changed)) {
      return std::move(*error);
    }
    bonus = std::get<login_bonus::State>(changed);
  }
  auto unknown_reference = change.unknown_reference;
  if (!unknown_reference && unknown_limited_item) {
    unknown_reference = "limited item " + std::to_string(*unknown_limited_item);
  }
  if (unknown_reference) {
    return http::Error{.status = 422,
                       .code = "unknown_reference",
                       .message = *unknown_reference + " does not exist"};
  }
  if (auto error = limited_item::change_user_statuses(
          transaction, user_id, change.limited_items, clock.now())) {
    return *std::move(error);
  }
  if (change.access_token_expires_at || change.refresh_token_expires_at) {
    transaction.execute(
        "UPDATE users SET "
        "access_token_expires_at = COALESCE($2, access_token_expires_at), "
        "refresh_token_expires_at = COALESCE($3, refresh_token_expires_at) "
        "WHERE id = $1",
        {user_id, change.access_token_expires_at,
         change.refresh_token_expires_at});
  }
  wallet::change_balance(transaction, user_id, change.balance);
  if (change.stamina) {
    user::write_stamina(transaction, user_id, *change.stamina);
  }
  if (change.inventory) {
    inventory::replace_slots(transaction, user_id, *change.inventory,
                             clock.now());
  }
  if (change.presents) {
    present::replace_presents(transaction, user_id, *change.presents,
                              clock.now());
  }
  if (bonus) {
    login_bonus::write_state(transaction, user_id, *bonus);
  }
  if (change.quest_in_progress) {
    quest::replace_progress(transaction, user_id,
                            change.quest_in_progress->progress);
  }
  const db::Result result = transaction.execute(
      "SELECT access_token_expires_at, refresh_token_expires_at "
      "FROM users WHERE id = $1",
      {user_id});
  const db::Row& row = result.rows.at(0);
  return UserState{
      .user_id = user_id,
      .access_token_expires_at = row.at(0).get<db::Timestamp>(),
      .refresh_token_expires_at = row.at(1).get<db::Timestamp>(),
      .balance = wallet::read_balance(transaction, user_id),
      .stamina = user::read_stamina(transaction, user_id),
      .inventory = inventory::read_slots(transaction, user_id),
      .presents = present::read_unreceived(transaction, user_id),
      .bonus = login_bonus::read_state(transaction, user_id),
      .quest_in_progress = quest::read_progress(transaction, user_id),
      .limited_items = limited_item::read_user_statuses(transaction, user_id)};
}

std::string to_text(db::Timestamp time) {
  return sim::to_utc_text(std::chrono::floor<std::chrono::milliseconds>(time));
}

http::Response to_response(const UserState& state) {
  nlohmann::json slots = nlohmann::json::array();
  for (const inventory::Slot& slot : state.inventory) {
    slots.push_back(inventory::to_json(slot));
  }
  nlohmann::json presents = nlohmann::json::array();
  for (const present::Present& present : state.presents) {
    presents.push_back(present::to_json(present));
  }
  nlohmann::json last_date = nullptr;
  if (state.bonus.last_date) {
    last_date = std::format("{:%Y-%m-%d}", *state.bonus.last_date);
  }
  nlohmann::json quest_in_progress = nullptr;
  if (state.quest_in_progress) {
    quest_in_progress = quest::to_json(*state.quest_in_progress);
  }
  nlohmann::json limited_items = nlohmann::json::array();
  for (const limited_item::UserStatus& item : state.limited_items) {
    limited_items.push_back(limited_item::to_json(item));
  }
  return http::json_response(
      200,
      {{"user_id", state.user_id},
       {"access_token_expires_at", to_text(state.access_token_expires_at)},
       {"refresh_token_expires_at", to_text(state.refresh_token_expires_at)},
       {"wallet", wallet::to_json(state.balance)},
       {"stamina",
        {{"current", state.stamina.current},
         {"updated_at", sim::to_utc_text(state.stamina.updated_at)}}},
       {"inventory", std::move(slots)},
       {"presents", std::move(presents)},
       {"last_login_bonus_date", std::move(last_date)},
       {"login_bonus_consecutive_days", state.bonus.consecutive_days},
       {"quest_in_progress", std::move(quest_in_progress)},
       {"limited_items", std::move(limited_items)}});
}

}  // namespace

server::Handler user_handler(const master::Items& items,
                             const master::Quests& quests,
                             const sim::Clock& clock) {
  return [&items, &quests,
          &clock](const server::ExchangePtr& exchange) -> server::Step {
    const auto user_id = http::parse_id(exchange->parameters.at("user_id"));
    if (!user_id) {
      return http::error_response(http::invalid_id("user_id"));
    }
    auto change = parse_change(exchange->request.body, items, quests);
    if (const auto* error = std::get_if<http::Error>(&change)) {
      return http::error_response(*error);
    }
    return server::on_worker(
        server::WorkerGroup::kAdmin,
        [&clock, user_id = *user_id,
         change = std::get<UserChange>(std::move(change))](
            db::Connection& connection) -> UserResult {
          const auto transaction = connection.begin();
          auto result = apply_change(*transaction, user_id, change, clock);
          if (!std::holds_alternative<http::Error>(result)) {
            transaction->commit();
          }
          return result;
        },
        [](const UserResult& result) {
          if (const auto* error = std::get_if<http::Error>(&result)) {
            return http::error_response(*error);
          }
          return to_response(std::get<UserState>(result));
        });
  };
}

}  // namespace ghost::admin
