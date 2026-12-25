#include "ghost/admin/raid_handler.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/raid/raid.hpp"

namespace ghost::admin {
namespace {

using RaidResult = std::variant<raid::Raid, http::Error>;

std::variant<raid::HpChange, http::Error> parse_change(
    const std::string& text) {
  http::JsonBody body(text);
  const auto max_hp = body.required_integer("max_hp", 1, raid::kMaxHpLimit);
  const auto current_hp =
      body.required_integer("current_hp", 0, raid::kMaxHpLimit);
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  if (current_hp > max_hp) {
    return http::invalid_parameter("current_hp must be at most max_hp");
  }
  return raid::HpChange{.max_hp = max_hp, .current_hp = current_hp};
}

}  // namespace

server::Handler change_raid(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    const auto id = http::parse_id(exchange->parameters.at("raid_id"));
    if (!id) {
      return http::error_response(http::invalid_id("raid_id"));
    }
    const auto change = parse_change(exchange->request.body);
    if (const auto* error = std::get_if<http::Error>(&change)) {
      return http::error_response(*error);
    }
    return server::on_worker(
        server::WorkerGroup::kAdmin,
        [id = *id, change = std::get<raid::HpChange>(change),
         &clock](db::Connection& connection) -> RaidResult {
          const auto transaction = connection.begin();
          auto result = raid::change_hp(*transaction, id, change, clock.now());
          if (!std::holds_alternative<http::Error>(result)) {
            transaction->commit();
          }
          return result;
        },
        [](const RaidResult& result) {
          if (const auto* error = std::get_if<http::Error>(&result)) {
            return http::error_response(*error);
          }
          return http::json_response(200,
                                     raid::to_json(std::get<raid::Raid>(result)));
        });
  };
}

}  // namespace ghost::admin
