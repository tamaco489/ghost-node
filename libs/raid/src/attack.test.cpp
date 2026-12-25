#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/raid/raid.hpp"

namespace ghost::raid {
namespace {

using namespace std::chrono_literals;
using Events = std::vector<std::string>;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kTokenExpires =
    std::chrono::sys_days{2027y / 1 / 1};

class RecordingClock final : public sim::Clock {
 public:
  explicit RecordingClock(Events& events) : events_(events) {}

  [[nodiscard]] TimePoint now() const override {
    events_.emplace_back("clock");
    return kNow;
  }

 private:
  Events& events_;
};

// 攻撃の処理が読む値。
struct State {
  sim::Clock::TimePoint token_expires_at = kTokenExpires;
  bool has_raid = true;
  std::int64_t current_hp = 1000;
};

// 起きたことを順に記録し、state の値を返す接続。
class FakeConnection final : public db::Connection {
 public:
  FakeConnection(Events& events, const State& state)
      : events_(events), state_(state) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : events_(connection.events_), state_(connection.state_) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      if (sql.find("access_token_expires_at") != std::string::npos) {
        events_.emplace_back("authenticate");
        return {.rows = {{state_.token_expires_at}}};
      }
      if (sql.find("FOR UPDATE") != std::string::npos) {
        events_.emplace_back("lock");
        if (!state_.has_raid) {
          return {};
        }
        return {.rows = {{state_.current_hp}}};
      }
      if (sql.starts_with("INSERT")) {
        events_.emplace_back("insert");
        return {};
      }
      events_.emplace_back(sql.find("'defeated'") != std::string::npos
                               ? "defeat"
                               : "update");
      return {};
    }
    void commit() override { events_.emplace_back("commit"); }

   private:
    Events& events_;
    const State& state_;
  };

  Events& events_;
  State state_;
};

struct AttackOutcome {
  std::variant<AttackResult, http::Error> result;
  Events events;
};

AttackOutcome run_attack(const State& state, std::int64_t damage) {
  Events events;
  const RecordingClock clock(events);
  FakeConnection connection(events, state);
  const auto transaction = connection.begin();
  auto result = attack(*transaction, 1, 2, damage, clock,
                       [&events] { events.emplace_back("wait"); });
  return {.result = std::move(result), .events = std::move(events)};
}

std::string code_of(const AttackOutcome& outcome) {
  const auto* error = std::get_if<http::Error>(&outcome.result);
  return error == nullptr ? "" : error->code;
}

TEST(Attack, WaitsAndReadsClockAfterLock) {
  const auto outcome = run_attack({.current_hp = 1000}, 300);
  const auto& result = std::get<AttackResult>(outcome.result);
  EXPECT_EQ(result.raid_id, 1);
  EXPECT_EQ(result.damage_dealt, 300);
  EXPECT_EQ(result.current_hp, 700);
  EXPECT_FALSE(result.defeated);
  EXPECT_EQ(outcome.events,
            Events({"lock", "wait", "clock", "insert", "update"}));
}

TEST(Attack, TruncatesDamageToRemainingHpAndDefeats) {
  const auto outcome = run_attack({.current_hp = 50}, 100'000);
  const auto& result = std::get<AttackResult>(outcome.result);
  EXPECT_EQ(result.damage_dealt, 50);
  EXPECT_EQ(result.current_hp, 0);
  EXPECT_TRUE(result.defeated);
  EXPECT_EQ(outcome.events,
            Events({"lock", "wait", "clock", "insert", "defeat"}));
}

TEST(Attack, DefeatsWhenDamageEqualsRemainingHp) {
  const auto outcome = run_attack({.current_hp = 100}, 100);
  const auto& result = std::get<AttackResult>(outcome.result);
  EXPECT_EQ(result.damage_dealt, 100);
  EXPECT_TRUE(result.defeated);
}

TEST(Attack, WaitsBeforeRejectingDefeatedRaid) {
  const auto outcome = run_attack({.current_hp = 0}, 10);
  EXPECT_EQ(code_of(outcome), "raid_defeated");
  EXPECT_EQ(std::get<http::Error>(outcome.result).status, 409);
  EXPECT_EQ(outcome.events, Events({"lock", "wait", "clock"}));
}

TEST(Attack, DoesNotWaitForUnknownRaid) {
  const auto outcome = run_attack({.has_raid = false}, 10);
  EXPECT_EQ(code_of(outcome), "raid_not_found");
  EXPECT_EQ(std::get<http::Error>(outcome.result).status, 404);
  EXPECT_EQ(outcome.events, Events({"lock"}));
}

struct HandlerOutcome {
  http::Response response;
  Events events;
};

// 処理を最後まで進める。
HandlerOutcome run_handler(const State& state, const std::string& id,
                           const std::string& body) {
  Events events;
  const RecordingClock clock(events);
  FakeConnection connection(events, state);
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  exchange->request.body = body;
  exchange->parameters = {{"raid_id", id}};
  const server::Step first = attack_handler(clock)(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
  const server::Step last = offload.work(connection)();
  return {.response = std::get<http::Response>(last.action),
          .events = std::move(events)};
}

TEST(AttackHandler, RespondsRightAfterCommit) {
  const auto outcome = run_handler({}, "1", R"({"damage":300})");
  EXPECT_EQ(outcome.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(outcome.response.body),
            nlohmann::json({{"raid_id", 1},
                            {"damage_dealt", 300},
                            {"current_hp", 700},
                            {"defeated", false}}));
  EXPECT_EQ(outcome.events,
            Events({"clock", "authenticate", "lock", "clock", "insert",
                    "update", "commit"}));
}

TEST(AttackHandler, ChecksTokenThenIdThenBodyThenRaid) {
  const auto expired =
      run_handler({.token_expires_at = kNow}, "0", R"({"damage":0})");
  EXPECT_EQ(expired.response.status, 401);
  EXPECT_EQ(expired.events, Events({"clock", "authenticate"}));

  for (const std::string id : {"0", "01", "x", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    const auto invalid = run_handler({}, id, R"({"damage":1})");
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(invalid.events, Events({"clock", "authenticate"}));
  }
  for (const std::string body :
       {"", "[]", "{}", R"({"damage":0})", R"({"damage":100001})",
        R"({"damage":1.5})", R"({"damage":"1"})", R"({"damage":null})",
        R"({"damage":1,"extra":1})", R"({"damage":1,"damage":1})"}) {
    SCOPED_TRACE(body);
    const auto invalid = run_handler({.has_raid = false}, "1", body);
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(nlohmann::json::parse(invalid.response.body)["error"]["code"],
              "invalid_parameter");
    EXPECT_EQ(invalid.events, Events({"clock", "authenticate"}));
  }
  for (const std::string body : {R"({"damage":1})", R"({"damage":100000})"}) {
    SCOPED_TRACE(body);
    EXPECT_EQ(run_handler({}, "1", body).response.status, 200);
  }
  const auto missing =
      run_handler({.has_raid = false}, "7", R"({"damage":1})");
  EXPECT_EQ(missing.response.status, 404);
  EXPECT_EQ(nlohmann::json::parse(missing.response.body),
            nlohmann::json({{"error",
                             {{"code", "raid_not_found"},
                              {"message", "raid 7 was not found"}}}}));
  const auto defeated = run_handler({.current_hp = 0}, "1", R"({"damage":1})");
  EXPECT_EQ(defeated.response.status, 409);
  EXPECT_EQ(
      nlohmann::json::parse(defeated.response.body)["error"]["code"],
      "raid_defeated");
}

}  // namespace
}  // namespace ghost::raid
