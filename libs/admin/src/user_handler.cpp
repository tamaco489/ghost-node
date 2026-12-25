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

namespace ghost::admin {
namespace {

// 値のない項目は変えない。
struct UserChange {
  std::optional<db::Timestamp> access_token_expires_at;
  std::optional<db::Timestamp> refresh_token_expires_at;
};

struct UserState {
  std::int64_t user_id;
  db::Timestamp access_token_expires_at;
  db::Timestamp refresh_token_expires_at;
};

using UserResult = std::variant<UserState, http::Error>;

std::variant<UserChange, http::Error> parse_change(const std::string& text) {
  http::JsonBody body(text);
  const auto access_text = body.optional_string("access_token_expires_at");
  const auto refresh_text = body.optional_string("refresh_token_expires_at");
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
  return UserChange{.access_token_expires_at = std::get<0>(access),
                    .refresh_token_expires_at = std::get<0>(refresh)};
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
  const db::Result result = transaction.execute(
      "SELECT access_token_expires_at, refresh_token_expires_at "
      "FROM users WHERE id = $1",
      {user_id});
  const db::Row& row = result.rows.at(0);
  return UserState{.user_id = user_id,
                   .access_token_expires_at = row.at(0).get<db::Timestamp>(),
                   .refresh_token_expires_at = row.at(1).get<db::Timestamp>()};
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
        return http::json_response(200,
                                   {{"user_id", state.user_id},
                                    {"access_token_expires_at",
                                     to_text(state.access_token_expires_at)},
                                    {"refresh_token_expires_at",
                                     to_text(state.refresh_token_expires_at)}});
      });
}

}  // namespace ghost::admin
