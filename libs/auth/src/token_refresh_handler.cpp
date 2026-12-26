#include "ghost/auth/token_refresh_handler.hpp"

#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/token.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/server/respond.hpp"

namespace ghost::auth {
namespace {

using RefreshResult = std::variant<RefreshedToken, http::Error>;

http::Response to_response(const RefreshResult& result) {
  if (const auto* error = std::get_if<http::Error>(&result)) {
    return http::error_response(*error);
  }
  const auto& token = std::get<RefreshedToken>(result);
  return http::json_response(
    200, {{"access_token", token.access_token},
          {"expires_at", sim::to_utc_text(token.expires_at)}}
  );
}

}  // namespace

server::Handler token_refresh_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    http::JsonBody body(exchange->request.body);
    const std::string token = body.required_string("refresh_token");
    if (const std::optional<http::Error> error =
          body.finish(http::UnknownFields::kIgnore)) {
      return http::error_response(*error);
    }
    const std::optional<std::int64_t> user_id = parse_refresh_token(token);
    if (!user_id) {
      return http::error_response(unauthorized());
    }
    return server::on_worker(
      server::WorkerGroup::kGeneral,
      [&clock, user_id = *user_id](db::Connection& connection) {
        const std::unique_ptr<db::Transaction> transaction = connection.begin();
        RefreshResult result = refresh(*transaction, user_id, clock.now());
        if (std::holds_alternative<RefreshedToken>(result)) {
          transaction->commit();
        }
        return result;
      },
      [exchange](const RefreshResult& result) {
        return server::respond_after_delay(exchange, to_response(result));
      }
    );
  };
}

}  // namespace ghost::auth
