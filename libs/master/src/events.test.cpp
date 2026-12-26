#include "ghost/master/events.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "test_master.hpp"

namespace ghost::master {
namespace {

// 決めた時刻を返す時計。
class FakeClock final : public sim::Clock {
 public:
  explicit FakeClock(TimePoint now) : now_(now) {}

  [[nodiscard]] TimePoint now() const override { return now_; }
  void set(TimePoint now) { now_ = now; }

 private:
  TimePoint now_;
};

db::Row event_row(std::int64_t id, const std::string& starts_at,
                  const std::string& ends_at) {
  return {id, "イベント", "ranking", at(starts_at), at(ends_at)};
}

Events make_events(std::vector<db::Row> rows) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{std::move(rows)});
  return Events(connection);
}

// 応答の `data` の ID を、並んだ順に返す。
std::vector<std::int64_t> ids_of(const http::Response& response) {
  std::vector<std::int64_t> ids;
  const nlohmann::json body = nlohmann::json::parse(response.body);
  for (const nlohmann::json& element : body.at("data")) {
    ids.push_back(element.at("id").get<std::int64_t>());
  }
  return ids;
}

TEST(MasterEvents, ReturnsEventsFromStartUntilJustBeforeEnd) {
  const Events events = make_events(
      {event_row(1, "2026-01-01T00:00:00Z", "2026-02-01T00:00:00Z")});
  FakeClock clock(at("2025-12-31T23:59:59.999Z"));
  const server::Handler handler = event_list_handler(events, clock);
  // 1 件もなくても、null ではなく空の配列にする
  EXPECT_EQ(run(handler).body, R"({"data":[]})");

  using Ids = std::vector<std::int64_t>;
  for (const std::string now :
       {"2026-01-01T00:00:00Z", "2026-01-01T00:00:00.001Z",
        "2026-01-31T23:59:59.999Z"}) {
    SCOPED_TRACE(now);
    clock.set(at(now));
    EXPECT_EQ(ids_of(run(handler)), Ids{1});
  }
  for (const std::string now :
       {"2026-02-01T00:00:00Z", "2026-02-01T00:00:00.001Z"}) {
    SCOPED_TRACE(now);
    clock.set(at(now));
    EXPECT_EQ(ids_of(run(handler)), Ids{});
  }
}

TEST(MasterEvents, ReturnsAllFieldsWithoutEtag) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{5}, "販売会", "limited_sale",
        at("2026-01-01T09:00:00+09:00"),
        db::Timestamp(at("2026-02-01T00:00:00.001Z")) +
            std::chrono::microseconds{999}}}});
  const Events events(connection);
  const FakeClock clock(at("2026-01-15T00:00:00Z"));
  const http::Response response = run(event_list_handler(events, clock));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_FALSE(header_of(response, "ETag").has_value());
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"data",
                             {{{"id", 5},
                               {"name", "販売会"},
                               {"type", "limited_sale"},
                               {"starts_at", "2026-01-01T00:00:00.000Z"},
                               {"ends_at", "2026-02-01T00:00:00.001Z"}}}}}));
}

TEST(MasterEvents, SortsByStartThenId) {
  const std::string end = "2026-12-31T00:00:00Z";
  const Events events =
      make_events({event_row(3, "2026-01-02T00:00:00Z", end),
                   event_row(1, "2026-01-03T00:00:00Z", end),
                   event_row(4, "2026-01-01T00:00:00Z", end),
                   event_row(2, "2026-01-02T00:00:00Z", end)});
  const FakeClock clock(at("2026-06-01T00:00:00Z"));
  EXPECT_EQ(ids_of(run(event_list_handler(events, clock))),
            (std::vector<std::int64_t>{4, 2, 3, 1}));
}

TEST(MasterEvents, UsesTimeBeforeDelay) {
  const Events events = make_events(
      {event_row(1, "2026-01-01T00:00:00Z", "2026-02-01T00:00:00Z")});
  FakeClock clock(at("2026-01-15T00:00:00Z"));
  const server::Step step = event_list_handler(
      events, clock)(std::make_shared<const server::Exchange>());
  const auto* wait = std::get_if<server::Wait>(&step.action);
  ASSERT_NE(wait, nullptr);
  clock.set(at("2026-03-01T00:00:00Z"));
  const server::Step last = wait->next();
  const auto* response = std::get_if<http::Response>(&last.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(ids_of(*response), std::vector<std::int64_t>{1});
}

TEST(MasterEvents, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Events>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}})),
            "イベントのマスター (events) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(
      load_failure<Events>(FakeConnection(db::Error("failed", "42P01", false))),
      "イベントのマスターの表 (events) がない。"
      "just db-load all でデータを入れてから、もう一度起動する");
}

}  // namespace
}  // namespace ghost::master
