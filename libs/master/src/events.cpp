#include "ghost/master/events.hpp"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <string_view>
#include <utility>

#include "ghost/db/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/master/no_data.hpp"

namespace ghost::master {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

db::Result read_events(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    db::Result result = transaction->execute(
        "SELECT id, name, type, starts_at, ends_at FROM events", {});
    transaction->commit();
    return result;
  } catch (const db::Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      throw_no_data("イベントのマスターの表 (events) がない");
    }
    throw;
  }
}

sim::Clock::TimePoint read_time(const db::Value& value) {
  return std::chrono::floor<sim::Clock::TimePoint::duration>(
      value.get<db::Timestamp>());
}

nlohmann::json to_json(const Event& event) {
  return {{"id", event.id},
          {"name", event.name},
          {"type", event.type},
          {"starts_at", sim::to_utc_text(event.starts_at)},
          {"ends_at", sim::to_utc_text(event.ends_at)}};
}

}  // namespace

Events::Events(db::Connection& connection) {
  const db::Result result = read_events(connection);
  if (result.rows.empty()) {
    throw_no_data("イベントのマスター (events) が 1 件もない");
  }
  events_.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    events_.push_back({.id = row.at(0).get<std::int64_t>(),
                       .name = row.at(1).get<std::string>(),
                       .type = row.at(2).get<std::string>(),
                       .starts_at = read_time(row.at(3)),
                       .ends_at = read_time(row.at(4))});
  }
  // SQL では並べない。切り捨てる前の時刻で並び、同じ時刻の ID の順がずれうる
  std::ranges::sort(events_, {}, [](const Event& event) {
    return std::pair(event.starts_at, event.id);
  });
}

server::Handler event_list_handler(const Events& events,
                                   const sim::Clock& clock) {
  return [&events,
          &clock](const server::ExchangePtr& exchange) -> server::Step {
    const sim::Clock::TimePoint now = clock.now();
    nlohmann::json data = nlohmann::json::array();
    for (const Event& event : events.events()) {
      if (event.starts_at <= now && now < event.ends_at) {
        data.push_back(to_json(event));
      }
    }
    return server::Wait{
        .delay = exchange->take_delay(),
        .next = [response = http::json_response(
                     200, {{"data", std::move(data)}})] { return response; }};
  };
}

}  // namespace ghost::master
