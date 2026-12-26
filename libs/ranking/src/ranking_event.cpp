#include "ranking_event.hpp"

#include <algorithm>
#include <string>

#include "ghost/http/id.hpp"

namespace ghost::ranking {
namespace {

// 種類が ranking のイベント。なければ nullptr
const master::Event* find_ranking_event(const master::Events& events,
                                        std::int64_t id) {
  const auto& all = events.events();
  const auto found =
      std::ranges::find_if(all, [id](const master::Event& event) {
        return event.id == id && event.type == "ranking";
      });
  return found == all.end() ? nullptr : &*found;
}

http::Error event_not_found(std::int64_t id) {
  return {.status = 404,
          .code = "event_not_found",
          .message = "ranking event " + std::to_string(id) + " was not found"};
}

}  // namespace

std::variant<std::int64_t, http::Error> parse_event_id(
    const server::Exchange& exchange) {
  const auto id = http::parse_id(exchange.parameters.at("event_id"));
  if (!id) {
    return http::invalid_id("event_id");
  }
  return *id;
}

std::variant<const master::Event*, http::Error> find_event(
    const master::Events& events, std::int64_t id) {
  const master::Event* event = find_ranking_event(events, id);
  if (event == nullptr) {
    return event_not_found(id);
  }
  return event;
}

}  // namespace ghost::ranking
