#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/raid/raid.hpp"
#include "ghost/server/endpoint_injection.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::raid {
namespace {

using namespace std::chrono_literals;
using Events = std::vector<std::string>;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 1};
constexpr const char* kStatusEndpoint = "GET /v1/raids/{raid_id}";

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

// 起きたことを順に記録する接続。レイドは 1 だけがある。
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
      if (sql.find("access_token_expires_at") != std::string::npos) {
        events_.emplace_back("authenticate");
        return {.rows = {{kNow + 1h}}};
      }
      events_.emplace_back("read");
      if (params.at(0).get<std::int64_t>() != 1) {
        return {};
      }
      return {.rows = {{"氷の巨竜", std::int64_t{5000}, std::int64_t{4000},
                        "active", std::optional<db::Timestamp>(),
                        std::optional<std::int64_t>()}}};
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
HandlerResult run_worker(const std::string& id, sim::Injection* injection) {
  const FixedClock clock;
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  exchange->parameters = {{"raid_id", id}};
  exchange->injection =
      std::make_shared<server::EndpointInjection>(*injection, kStatusEndpoint);
  const server::Step first = status_handler(clock)(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kGeneral);
  Events events;
  FakeConnection connection(events);
  server::Step step = offload.work(connection)();
  return {.step = std::move(step), .events = std::move(events)};
}

TEST(StatusHandler, FailsBeforeReadOnlyForValidRequests) {
  sim::Random random;
  sim::Injection injection(random, {{kStatusEndpoint, {}}},
                           {{std::string(server::kDatabaseTarget), {}}});
  ASSERT_EQ(injection.change_target(server::kDatabaseTarget, {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  for (const std::string id : {"0", "01", "x", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    const auto invalid = run_worker(id, &injection);
    const auto& response = std::get<http::Response>(invalid.step.action);
    EXPECT_EQ(response.status, 400);
    EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"],
              "invalid_parameter");
    EXPECT_EQ(invalid.events, Events({"authenticate"}));
  }
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 1);
  const auto failed = run_worker("1", &injection);
  EXPECT_EQ(std::get<http::Response>(failed.step.action).status, 500);
  EXPECT_EQ(failed.events, Events({"authenticate"}));
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 0);

  const auto succeeded = run_worker("1", &injection);
  EXPECT_EQ(succeeded.events, Events({"authenticate", "read", "commit"}));
  const server::Step last =
      std::get<server::Wait>(succeeded.step.action).next();
  const auto& response = std::get<http::Response>(last.action);
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(response.body)["current_hp"], 4000);
}

}  // namespace
}  // namespace ghost::raid
