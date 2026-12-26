#include "request.hpp"

#include <cstdint>
#include <string>
#include <utility>

#include "ghost/server/respond.hpp"

namespace ghost::quest {

std::variant<const master::Quest*, http::Error> find_quest(
  const server::Exchange& exchange,
  const master::Quests& quests
) {
  std::variant<std::int64_t, http::Error> id =
    server::parse_path_id(exchange, "quest_id");
  if (auto* error = std::get_if<http::Error>(&id)) {
    return std::move(*error);
  }
  const auto quest_id = std::get<std::int64_t>(id);
  const master::Quest* quest = quests.find(quest_id);
  if (quest == nullptr) {
    return http::Error{
      .status = 404,
      .code = "quest_not_found",
      .message = "quest " + std::to_string(quest_id) + " was not found"
    };
  }
  return quest;
}

}  // namespace ghost::quest
