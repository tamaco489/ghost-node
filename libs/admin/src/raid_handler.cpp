#include "ghost/admin/raid_handler.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/raid/raid.hpp"
#include "ghost/server/respond.hpp"

namespace ghost::admin {
namespace {

std::variant<raid::HpChange, http::Error> parse_change(
  const std::string& text
) {
  http::JsonBody body(text);
  const std::int64_t max_hp =
    body.required_integer("max_hp", 1, raid::kMaxHpLimit);
  const std::int64_t current_hp =
    body.required_integer("current_hp", 0, raid::kMaxHpLimit);
  if (std::optional<http::Error> error =
        body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  if (current_hp > max_hp) {
    return http::invalid_parameter("current_hp must be at most max_hp");
  }
  return raid::HpChange{.max_hp = max_hp, .current_hp = current_hp};
}

}  // namespace

server::Handler raid_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    const std::variant<std::int64_t, http::Error> id =
      server::parse_path_id(*exchange, "raid_id");
    if (const auto* error = std::get_if<http::Error>(&id)) {
      return http::error_response(*error);
    }
    const std::variant<raid::HpChange, http::Error> change =
      parse_change(exchange->request.body);
    if (const auto* error = std::get_if<http::Error>(&change)) {
      return http::error_response(*error);
    }
    return server::on_transaction(
      server::WorkerGroup::kAdmin,
      [id = std::get<std::int64_t>(id),
       change = std::get<raid::HpChange>(change),
       &clock](db::Transaction& transaction) {
        return raid::change_hp(transaction, id, change, clock.now());
      },
      [](const raid::Raid& changed) {
        return http::json_response(200, raid::to_json(changed));
      }
    );
  };
}

}  // namespace ghost::admin
