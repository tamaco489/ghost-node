#include "ghost/admin/user_handler.hpp"

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "date_time.hpp"
#include "ghost/auth/auth.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/user/stamina.hpp"
#include "ghost/user/stamina_store.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::admin {
namespace {

// 通貨の列 (wallets の bigint) の最大値 (約 9.2 * 10^18) よりずっと小さくする。
// 設定した値に、そのあとの獲得や 3 種類の合計を足しても、あふれないため。
constexpr std::int64_t kMaxCurrency = 1'000'000'000'000'000;
// スタミナの列 (staminas.current の int) の最大値 (2'147'483'647) の半分より
// 小さくする。設定した値に、回復や付与の数を足しても、あふれないため。
constexpr std::int64_t kMaxStaminaCurrent = 1'000'000'000;

// 値のない項目は変えない。
struct UserChange {
  std::optional<db::Timestamp> access_token_expires_at;
  std::optional<db::Timestamp> refresh_token_expires_at;
  wallet::BalanceChange balance;
  std::optional<user::StoredStamina> stamina;
};

struct UserState {
  std::int64_t user_id;
  db::Timestamp access_token_expires_at;
  db::Timestamp refresh_token_expires_at;
  wallet::Balance balance;
  // 回復を計算しない、DB の値
  user::StoredStamina stamina;
};

using UserResult = std::variant<UserState, http::Error>;

std::variant<UserChange, http::Error> parse_change(const std::string& text) {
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
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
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
                    .stamina = std::nullopt};
  if (const auto& updated_at = std::get<0>(stamina_time)) {
    change.stamina = {.current = static_cast<std::int32_t>(stamina_current),
                      .updated_at = *updated_at};
  }
  return change;
}

UserResult apply_change(db::Transaction& transaction, std::int64_t user_id,
                        const UserChange& change) {
  if (!auth::lock_user(transaction, user_id)) {
    return http::Error{
        .status = 404,
        .code = "user_not_found",
        .message = "user " + std::to_string(user_id) + " was not found"};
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
  const db::Result result = transaction.execute(
      "SELECT access_token_expires_at, refresh_token_expires_at "
      "FROM users WHERE id = $1",
      {user_id});
  const db::Row& row = result.rows.at(0);
  return UserState{.user_id = user_id,
                   .access_token_expires_at = row.at(0).get<db::Timestamp>(),
                   .refresh_token_expires_at = row.at(1).get<db::Timestamp>(),
                   .balance = wallet::read_balance(transaction, user_id),
                   .stamina = user::read_stamina(transaction, user_id)};
}

std::string to_text(db::Timestamp time) {
  return sim::to_utc_text(std::chrono::floor<std::chrono::milliseconds>(time));
}

}  // namespace

server::Step change_user(const server::ExchangePtr& exchange) {
  const auto user_id = http::parse_id(exchange->parameters.at("user_id"));
  if (!user_id) {
    return http::error_response(http::invalid_id("user_id"));
  }
  const auto change = parse_change(exchange->request.body);
  if (const auto* error = std::get_if<http::Error>(&change)) {
    return http::error_response(*error);
  }
  return server::on_worker(
      server::WorkerGroup::kAdmin,
      [user_id = *user_id, change = std::get<UserChange>(change)](
          db::Connection& connection) -> UserResult {
        const auto transaction = connection.begin();
        auto result = apply_change(*transaction, user_id, change);
        if (!std::holds_alternative<http::Error>(result)) {
          transaction->commit();
        }
        return result;
      },
      [](const UserResult& result) {
        if (const auto* error = std::get_if<http::Error>(&result)) {
          return http::error_response(*error);
        }
        const auto& state = std::get<UserState>(result);
        return http::json_response(
            200,
            {{"user_id", state.user_id},
             {"access_token_expires_at",
              to_text(state.access_token_expires_at)},
             {"refresh_token_expires_at",
              to_text(state.refresh_token_expires_at)},
             {"wallet", wallet::to_json(state.balance)},
             {"stamina",
              {{"current", state.stamina.current},
               {"updated_at", sim::to_utc_text(state.stamina.updated_at)}}}});
      });
}

}  // namespace ghost::admin
