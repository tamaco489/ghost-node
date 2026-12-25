#include "ghost/ranking/top.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/server/endpoint_injection.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::ranking {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};
constexpr const char* kEndpoint = "GET /v1/rankings/{event_id}";

class AdjustedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return time; }

  TimePoint time = kStart;
};

// 認証を通し、上位の 3 人を返す接続。
class FakeConnection final : public db::Connection {
 public:
  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<Transaction>(*this);
  }

  // 集計した回数。失敗も数える
  int aggregations = 0;
  bool fails = false;
  sim::Clock::TimePoint token_expires_at = kEnd;

 private:
  class Transaction final : public db::Transaction {
   public:
    explicit Transaction(FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      if (sql.find("access_token_expires_at") != std::string::npos) {
        return {.rows = {{connection_.token_expires_at}}};
      }
      ++connection_.aggregations;
      if (connection_.fails) {
        throw std::runtime_error("failed");
      }
      return {.rows = {{std::int64_t{30}, "c", std::int64_t{300}},
                       {std::int64_t{10}, "a", std::int64_t{200}},
                       {std::int64_t{20}, "b", std::int64_t{200}}}};
    }
    void commit() override {}

   private:
    FakeConnection& connection_;
  };
};

// 1 と 3 が ranking、2 が raid のイベントを読んだマスター。
class EventsConnection final : public db::Connection {
 public:
  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<Transaction>();
  }

 private:
  class Transaction final : public db::Transaction {
   public:
    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      return {.rows = {{std::int64_t{1}, "1", "ranking", kStart, kEnd},
                       {std::int64_t{2}, "2", "raid", kStart, kEnd},
                       {std::int64_t{3}, "3", "ranking", kStart, kEnd}}};
    }
    void commit() override {}
  };
};

master::Events make_events() {
  EventsConnection connection;
  return master::Events(connection);
}

std::string error_code(const http::Response& response) {
  return nlohmann::json::parse(response.body)["error"]["code"];
}

class TopHandler : public ::testing::Test {
 protected:
  // 認証と検査を終え、キャッシュを探したあとの、次にすることを返す。
  // 引数はどちらも文字列だが、テストの中でしか呼ばない
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  server::Step look_up(const std::string& id = "1",
                       const std::string& query = "") {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {{"Authorization", "Bearer user-2"}};
    exchange->request.query = query;
    exchange->parameters = {{"event_id", id}};
    exchange->injection =
        std::make_shared<server::EndpointInjection>(injection_, kEndpoint);
    return run_work(handler_(exchange));
  }

  // step がワーカーを使うことを確かめ、続きの処理まで動かす。
  server::Step run_work(const server::Step& step) {
    const auto& offload = std::get<server::Offload>(step.action);
    EXPECT_EQ(offload.group, server::WorkerGroup::kGeneral);
    return offload.work(connection_)();
  }

  // 集計する役目を受け取った step を、応答まで進める。
  http::Response aggregate(server::Step step) {
    server::Step read = std::get<server::Wait>(step.action).next();
    if (auto* failed = std::get_if<http::Response>(&read.action)) {
      return std::move(*failed);
    }
    const server::Step delay = run_work(read);
    const auto& wait = std::get<server::Wait>(delay.action);
    EXPECT_EQ(wait.delay, 300ms);
    return std::get<http::Response>(wait.next().action);
  }

  // 集計の終わりを待つ step を待たせる。起きると woken を増やす。
  static void suspend(const server::Step& step, int& woken) {
    std::get<server::Suspend>(step.action).start([&woken] { ++woken; });
  }

  static server::Step resume(const server::Step& step) {
    return std::get<server::Suspend>(step.action).next();
  }

  static bool aggregates(const server::Step& step) {
    return std::holds_alternative<server::Wait>(step.action);
  }
  static bool suspends(const server::Step& step) {
    return std::holds_alternative<server::Suspend>(step.action);
  }

  void fail_next(std::int64_t count) {
    EXPECT_EQ(injection_.change_target("database", {.fail_next = count}),
              sim::ChangeResult::kChanged);
  }

  const master::Events events_ = make_events();
  AdjustedClock clock_;
  TopCache cache_;
  FakeConnection connection_;
  sim::Random random_;
  sim::Injection injection_{
      random_,
      {{kEndpoint, {.defaults = {.min_delay = 300ms, .max_delay = 300ms}}}},
      {{std::string(server::kDatabaseTarget), {}}}};
  const server::Handler handler_ = top_handler(events_, clock_, cache_);
};

TEST_F(TopHandler, RespondsWithEntriesInRankOrder) {
  const http::Response response = aggregate(look_up());
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json::parse(
                R"({"event_id":1,"aggregated_at":"2026-01-01T00:00:00.000Z",)"
                R"("entries":[{"rank":1,"user_id":30,"name":"c","score":300},)"
                R"({"rank":2,"user_id":10,"name":"a","score":200},)"
                R"({"rank":3,"user_id":20,"name":"b","score":200}]})"));
}

TEST_F(TopHandler, CutsCachedResultByLimit) {
  EXPECT_EQ(aggregate(look_up("1", "limit=1")).status, 200);
  // 1 件だけを求めた集計でも、キャッシュには全員を入れる
  for (const auto& [query, count] :
       {std::pair{"limit=2", 2U}, std::pair{"limit=100", 3U},
        std::pair{"", 3U}}) {
    SCOPED_TRACE(query);
    const server::Step step = look_up("1", query);
    const auto& response = std::get<http::Response>(step.action);
    EXPECT_EQ(nlohmann::json::parse(response.body)["entries"].size(), count);
  }
  EXPECT_EQ(connection_.aggregations, 1);
}

TEST_F(TopHandler, ChecksTokenThenParametersThenEventBeforeCache) {
  connection_.token_expires_at = kStart;
  const server::Step expired = look_up("0");
  EXPECT_EQ(std::get<http::Response>(expired.action).status, 401);
  connection_.token_expires_at = kEnd;

  for (const auto& [id, query] :
       {std::pair{"0", ""}, std::pair{"x", ""}, std::pair{"2", "limit=0"},
        std::pair{"1", "limit=101"}, std::pair{"1", "limit="},
        std::pair{"1", "limit=-1"}, std::pair{"1", "limit=1.5"},
        std::pair{"1", "limit=1&limit=1"}}) {
    SCOPED_TRACE(std::string(id) + "?" + query);
    const server::Step invalid = look_up(id, query);
    const auto& response = std::get<http::Response>(invalid.action);
    EXPECT_EQ(response.status, 400);
    EXPECT_EQ(error_code(response), "invalid_parameter");
  }
  for (const std::string id : {"2", "4"}) {
    SCOPED_TRACE(id);
    const server::Step missing = look_up(id);
    const auto& response = std::get<http::Response>(missing.action);
    EXPECT_EQ(response.status, 404);
    EXPECT_EQ(error_code(response), "event_not_found");
  }
  EXPECT_EQ(connection_.aggregations, 0);
}

TEST_F(TopHandler, OnlyOneAggregatesAndOthersWaitWithoutCache) {
  server::Step first = look_up();
  const server::Step second = look_up();
  const server::Step third = look_up();
  ASSERT_TRUE(aggregates(first));
  ASSERT_TRUE(suspends(second));
  ASSERT_TRUE(suspends(third));
  int woken = 0;
  suspend(second, woken);
  suspend(third, woken);

  const http::Response response = aggregate(std::move(first));
  EXPECT_EQ(woken, 2);
  for (const server::Step* step : {&second, &third}) {
    const server::Step last = resume(*step);
    EXPECT_EQ(std::get<http::Response>(last.action).body, response.body);
  }
  EXPECT_EQ(connection_.aggregations, 1);
}

TEST_F(TopHandler, OthersGetOldResultWhileOneAggregates) {
  const http::Response old = aggregate(look_up());
  clock_.time += 30s;
  server::Step first = look_up();
  ASSERT_TRUE(aggregates(first));
  for (int i = 0; i < 3; ++i) {
    const server::Step other = look_up();
    ASSERT_TRUE(std::holds_alternative<http::Response>(other.action));
    EXPECT_EQ(std::get<http::Response>(other.action).body, old.body);
  }
  EXPECT_NE(aggregate(std::move(first)).body, old.body);
  EXPECT_EQ(connection_.aggregations, 2);
}

TEST_F(TopHandler, OneOfWaitersAggregatesAfterInjectedFailure) {
  fail_next(1);
  int woken = 0;
  server::Step first = look_up();
  const server::Step second = look_up();
  const server::Step third = look_up();
  suspend(second, woken);
  suspend(third, woken);
  EXPECT_EQ(aggregate(std::move(first)).status, 500);
  ASSERT_EQ(woken, 2);
  // 失敗を引いた 1 件は、DB で集計しない
  EXPECT_EQ(connection_.aggregations, 0);

  server::Step retried = resume(second);
  ASSERT_TRUE(aggregates(retried));
  const server::Step waiting = resume(third);
  ASSERT_TRUE(suspends(waiting));
  suspend(waiting, woken);
  EXPECT_EQ(aggregate(std::move(retried)).status, 200);
  EXPECT_EQ(woken, 3);
  const server::Step last = resume(waiting);
  EXPECT_EQ(std::get<http::Response>(last.action).status, 200);
  EXPECT_EQ(connection_.aggregations, 1);
}

TEST_F(TopHandler, WakesWaitersWhenAggregationThrows) {
  int woken = 0;
  server::Step first = look_up();
  const server::Step second = look_up();
  suspend(second, woken);
  connection_.fails = true;
  EXPECT_THROW(static_cast<void>(aggregate(std::move(first))),
               std::runtime_error);
  EXPECT_EQ(woken, 1);
  EXPECT_TRUE(aggregates(resume(second)));
}

TEST_F(TopHandler, CachedResponseKeepsFailNext) {
  EXPECT_EQ(aggregate(look_up()).status, 200);
  fail_next(1);
  const server::Step cached = look_up();
  EXPECT_EQ(std::get<http::Response>(cached.action).status, 200);
  EXPECT_EQ(injection_.fail_next("database"), 1);
}

TEST_F(TopHandler, AggregatesAgainWhenCacheIsClearedMeanwhile) {
  server::Step first = look_up();
  cache_.clear();
  EXPECT_EQ(aggregate(std::move(first)).status, 200);
  EXPECT_TRUE(aggregates(look_up()));
}

}  // namespace
}  // namespace ghost::ranking
