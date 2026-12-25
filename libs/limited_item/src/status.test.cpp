#include "ghost/limited_item/status.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/server/endpoint_injection.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;
using Events = std::vector<std::string>;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2030y / 1 / 1};
// 今より前に終わる販売期間
constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

constexpr std::int64_t kUser = 2;
constexpr std::int64_t kExpiredUser = 3;

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

// 起きたことを順に記録する接続。限定アイテムは 1 だけがある。
class FakeConnection final : public db::Connection {
 public:
  explicit FakeConnection(Events& events) : events_(events) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(events_);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(Events& events) : events_(events) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& params) override {
      const auto first = params.at(0).get<std::int64_t>();
      if (sql.find("access_token_expires_at") != std::string::npos) {
        events_.emplace_back("authenticate");
        return {.rows = {{first == kExpiredUser ? kNow : kNow + 1ms}}};
      }
      events_.emplace_back("read");
      EXPECT_EQ(params.at(1).get<std::int64_t>(), kUser);
      if (first != 1) {
        return {};
      }
      return {.rows = {{std::int64_t{1100}, std::int64_t{3000}, 100, 37, 20,
                        kStart, kEnd, "reserved"}}};
    }
    void commit() override { events_.emplace_back("commit"); }

   private:
    Events& events_;
  };

  Events& events_;
};

struct HandlerResult {
  server::Step step;
  Events events;
};

// ワーカーの処理が終わった、次の段まで進める。injection を渡すと、DB の障害を
// 掛ける。
HandlerResult run_worker(std::int64_t user_id, const std::string& id,
                         sim::Injection* injection = nullptr) {
  const FixedClock clock;
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {
      {"Authorization", "Bearer user-" + std::to_string(user_id)}};
  exchange->parameters = {{"limited_item_id", id}};
  if (injection != nullptr) {
    exchange->injection = std::make_shared<server::EndpointInjection>(
        *injection, "limited_item_status");
  }
  const server::Step first = status_handler(clock)(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kGeneral);
  Events events;
  FakeConnection connection(events);
  server::Step step = offload.work(connection)();
  return {.step = std::move(step), .events = std::move(events)};
}

TEST(StatusHandler, ReadsOnceAndWaitsAfterCommit) {
  const auto result = run_worker(kUser, "1");
  EXPECT_EQ(result.events, Events({"authenticate", "read", "commit"}));
  const server::Step last = std::get<server::Wait>(result.step.action).next();
  const auto& response = std::get<http::Response>(last.action);
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"id", 1},
                            {"item_id", 1100},
                            {"price_paid_gems", 3000},
                            {"stock_total", 100},
                            {"reserved_count", 37},
                            {"sold_count", 20},
                            {"remaining", 63},
                            {"sale_starts_at", "2026-01-01T00:00:00.000Z"},
                            {"sale_ends_at", "2027-01-01T00:00:00.000Z"},
                            {"my_status", "reserved"}}));
}

TEST(StatusHandler, ChecksTokenThenIdThenItemWithoutWaiting) {
  const auto expect_error = [](const HandlerResult& result, int status,
                               const std::string& code, const Events& events) {
    const auto* response = std::get_if<http::Response>(&result.step.action);
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->status, status);
    EXPECT_EQ(nlohmann::json::parse(response->body)["error"]["code"], code);
    EXPECT_EQ(result.events, events);
  };
  expect_error(run_worker(kExpiredUser, "0"), 401, "token_expired",
               {"authenticate"});
  for (const std::string id : {"0", "01", "x", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    expect_error(run_worker(kUser, id), 400, "invalid_parameter",
                 {"authenticate"});
  }
  expect_error(run_worker(kUser, "7"), 404, "limited_item_not_found",
               {"authenticate", "read"});
}

TEST(StatusHandler, FailsBeforeReadOnlyForValidRequests) {
  sim::Random random;
  sim::Injection injection(random, {{"limited_item_status", {}}},
                           {{std::string(server::kDatabaseTarget), {}}});
  ASSERT_EQ(injection.change_target(server::kDatabaseTarget, {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  const auto invalid = run_worker(kUser, "0", &injection);
  EXPECT_EQ(std::get<http::Response>(invalid.step.action).status, 400);
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 1);
  const auto failed = run_worker(kUser, "1", &injection);
  EXPECT_EQ(std::get<http::Response>(failed.step.action).status, 500);
  EXPECT_EQ(failed.events, Events({"authenticate"}));
  const auto succeeded = run_worker(kUser, "1", &injection);
  EXPECT_EQ(succeeded.events, Events({"authenticate", "read", "commit"}));
}

}  // namespace
}  // namespace ghost::limited_item
