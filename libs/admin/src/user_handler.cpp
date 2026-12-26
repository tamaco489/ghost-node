#include "ghost/admin/user_handler.hpp"

#include <chrono>
#include <cstdint>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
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
#include "user_inventory_change.hpp"
#include "user_limited_item_change.hpp"
#include "user_login_bonus_change.hpp"
#include "user_present_change.hpp"
#include "user_quest_change.hpp"

namespace ghost::admin {
namespace {

// 通貨の列 (wallets の bigint) の最大値は、約 9.2 * 10^18。
// それよりずっと小さくし、設定したあとに増えても、あふれない余裕を残す。
constexpr std::int64_t kMaxCurrency = 1'000'000'000'000'000;
// スタミナの列 (staminas.current の int) の最大値は 2'147'483'647。
// その半分より小さくし、設定したあとに増えても、あふれない余裕を残す。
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

// 本文の stamina。まだ確かめていない。
struct StaminaInput {
  std::int64_t current = 0;
  // stamina がなければ nullopt
  std::optional<std::string> updated_at;
};

// 本文に書かれた値。まだ確かめていない。
struct UserInput {
  std::optional<std::string> access_token_expires_at;
  std::optional<std::string> refresh_token_expires_at;
  wallet::BalanceChange balance;
  StaminaInput stamina;
  std::optional<std::vector<inventory::NewSlot>> inventory;
  std::optional<std::vector<PresentInput>> presents;
  LoginBonusInput bonus;
  std::optional<QuestInput> quest_in_progress;
  std::vector<LimitedItemInput> limited_items;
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

wallet::BalanceChange read_balance(http::JsonBody& body) {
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
  return balance;
}

StaminaInput read_stamina_input(http::JsonBody& body) {
  StaminaInput input;
  body.optional_object("stamina", http::UnknownFields::kReject,
                       [&input](http::JsonBody& fields) {
                         input.current = fields.required_integer(
                             "current", 0, kMaxStaminaCurrent);
                         input.updated_at =
                             fields.required_string("updated_at");
                       });
  return input;
}

// 本文の形を確かめて読む。値の意味は to_change で確かめる。
std::variant<UserInput, http::Error> read_input(const std::string& text) {
  http::JsonBody body(text);
  // 最初の誤りを返すので、読む順を変えない。
  // 波かっこの中は、書いた順に評価される
  UserInput input{.access_token_expires_at =
                      body.optional_string("access_token_expires_at"),
                  .refresh_token_expires_at =
                      body.optional_string("refresh_token_expires_at"),
                  .balance = read_balance(body),
                  .stamina = read_stamina_input(body),
                  .inventory = read_inventory(body),
                  .presents = read_presents(body),
                  .bonus = read_login_bonus(body),
                  .quest_in_progress = read_quest(body),
                  .limited_items = read_limited_items(body)};
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  return input;
}

// 値を確かめ、変更にする。最初の誤りを返すので、確かめる順を変えない。
std::variant<UserChange, http::Error> to_change(const UserInput& input,
                                                const master::Items& items,
                                                const master::Quests& quests) {
  if (auto error = check_slots(
          input.inventory.value_or(std::vector<inventory::NewSlot>()), items)) {
    return *std::move(error);
  }
  auto presents = to_new_presents(
      input.presents.value_or(std::vector<PresentInput>()), items);
  if (auto* error = std::get_if<http::Error>(&presents)) {
    return std::move(*error);
  }
  auto bonus = to_login_bonus_change(input.bonus);
  if (auto* error = std::get_if<http::Error>(&bonus)) {
    return std::move(*error);
  }
  auto quest_in_progress = to_quest_change(input.quest_in_progress);
  if (auto* error = std::get_if<http::Error>(&quest_in_progress)) {
    return std::move(*error);
  }
  auto limited_items = to_user_items(input.limited_items);
  if (auto* error = std::get_if<http::Error>(&limited_items)) {
    return std::move(*error);
  }
  auto access = parse_optional_date_time("access_token_expires_at",
                                         input.access_token_expires_at);
  if (auto* error = std::get_if<http::Error>(&access)) {
    return std::move(*error);
  }
  auto refresh = parse_optional_date_time("refresh_token_expires_at",
                                          input.refresh_token_expires_at);
  if (auto* error = std::get_if<http::Error>(&refresh)) {
    return std::move(*error);
  }
  auto stamina_time =
      parse_optional_date_time("stamina: updated_at", input.stamina.updated_at);
  if (auto* error = std::get_if<http::Error>(&stamina_time)) {
    return std::move(*error);
  }

  UserChange change{.access_token_expires_at = std::get<0>(access),
                    .refresh_token_expires_at = std::get<0>(refresh),
                    .balance = input.balance,
                    .stamina = std::nullopt,
                    .inventory = std::nullopt,
                    .presents = std::nullopt,
                    .bonus = std::get<0>(bonus),
                    .quest_in_progress = std::get<0>(quest_in_progress),
                    .limited_items = std::get<0>(std::move(limited_items)),
                    .unknown_reference = std::nullopt};
  if (const auto& updated_at = std::get<0>(stamina_time)) {
    change.stamina = {
        .current = static_cast<std::int32_t>(input.stamina.current),
        .updated_at = *updated_at};
  }
  change.inventory = input.inventory;
  if (input.presents) {
    change.presents = std::get<0>(std::move(presents));
  }
  change.unknown_reference = find_unknown_reference(change, items, quests);
  return change;
}

// ログインボーナスを変えるなら書く状態か、変えられない理由。
using CheckResult =
    std::variant<std::optional<login_bonus::State>, http::Error>;

// 行をロックし、変えられるかを確かめる。
CheckResult lock_and_check(db::Transaction& transaction, std::int64_t user_id,
                           const UserChange& change) {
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
  return bonus;
}

// 確かめた変更を書く。
std::optional<http::Error> write_change(
    db::Transaction& transaction, std::int64_t user_id,
    const UserChange& change, const std::optional<login_bonus::State>& bonus,
    const sim::Clock& clock) {
  if (auto error = limited_item::change_user_statuses(
          transaction, user_id, change.limited_items, clock.now())) {
    return error;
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
  return std::nullopt;
}

UserState read_user_state(db::Transaction& transaction, std::int64_t user_id) {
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

UserResult apply_change(db::Transaction& transaction, std::int64_t user_id,
                        const UserChange& change, const sim::Clock& clock) {
  auto checked = lock_and_check(transaction, user_id, change);
  if (auto* error = std::get_if<http::Error>(&checked)) {
    return std::move(*error);
  }
  if (auto error = write_change(transaction, user_id, change,
                                std::get<0>(checked), clock)) {
    return *std::move(error);
  }
  return read_user_state(transaction, user_id);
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
    const auto input = read_input(exchange->request.body);
    if (const auto* error = std::get_if<http::Error>(&input)) {
      return http::error_response(*error);
    }
    auto change = to_change(std::get<UserInput>(input), items, quests);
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
