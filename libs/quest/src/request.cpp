#include "request.hpp"

#include <string>

#include "ghost/http/id.hpp"

namespace ghost::quest {

std::variant<const master::Quest*, http::Error> find_quest(
    const server::Exchange& exchange, const master::Quests& quests) {
  const auto quest_id = http::parse_id(exchange.parameters.at("quest_id"));
  if (!quest_id) {
    return http::invalid_id("quest_id");
  }
  const master::Quest* quest = quests.find(*quest_id);
  if (quest == nullptr) {
    return http::Error{
        .status = 404,
        .code = "quest_not_found",
        .message = "quest " + std::to_string(*quest_id) + " was not found"};
  }
  return quest;
}

}  // namespace ghost::quest
