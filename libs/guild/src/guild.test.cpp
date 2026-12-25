#include "ghost/guild/guild.hpp"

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
#include "ghost/sim/random.hpp"

namespace ghost::guild {
namespace {

using namespace std::chrono_literals;
using Events = std::vector<std::string>;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

class RecordingClock final : public sim::Clock {
 public:
  RecordingClock(Events& events, TimePoint now) : events_(events), now_(now) {}

  [[nodiscard]] TimePoint now() const override {
    events_.emplace_back("clock");
    return now_;
  }

 private:
  Events& events_;
  TimePoint now_;
};

// 加入の処理が読む値。
struct State {
  sim::Clock::TimePoint token_expires_at = kEnd;
  bool has_guild = true;
  std::int32_t capacity = 30;
  std::int32_t member_count = 9;
  bool in_guild = false;
  // メンバーの行を足すときに、主キーとぶつかる
  bool has_conflict = false;
  // 寄付する側が、そのギルドのメンバーである
  bool is_member = true;
  std::int64_t shared_coins = 700;
  std::int64_t user_coins = 100;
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
      if (sql.find("FROM users") != std::string::npos) {
        events_.emplace_back("lock-user");
        return {.rows = {{std::int64_t{2}}}};
      }
      if (sql.starts_with("SELECT coins")) {
        events_.emplace_back("read-coins");
        return {.rows = {{state_.user_coins}}};
      }
      if (sql.find("AND guild_id") != std::string::npos) {
        events_.emplace_back("member");
        return state_.is_member ? db::Result{.rows = {{std::int64_t{1}}}}
                                : db::Result{};
      }
      if (sql.starts_with("SELECT shared_coins")) {
        events_.emplace_back("lock");
        if (!state_.has_guild) {
          return {};
        }
        return {.rows = {{state_.shared_coins}}};
      }
      if (sql.find("FOR UPDATE") != std::string::npos) {
        events_.emplace_back("lock");
        if (!state_.has_guild) {
          return {};
        }
        return {.rows = {{state_.capacity, state_.member_count}}};
      }
      if (sql.starts_with("SELECT guild_id")) {
        events_.emplace_back("find");
        return state_.in_guild ? db::Result{.rows = {{std::int64_t{2}}}}
                               : db::Result{};
      }
      if (sql.starts_with("INSERT")) {
        events_.emplace_back("insert");
        return state_.has_conflict ? db::Result{}
                                   : db::Result{.rows = {{std::int64_t{2}}}};
      }
      events_.emplace_back("update");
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

struct JoinResult {
  // 加入できたときは空
  std::string code;
  Events events;
};

JoinResult run_join(const State& state) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, state);
  const auto transaction = connection.begin();
  const auto result = join(*transaction, 1, 2, clock,
                           [&events] { events.emplace_back("wait"); });
  const auto* error = std::get_if<http::Error>(&result);
  return {.code = error == nullptr ? "" : error->code,
          .events = std::move(events)};
}

TEST(Join, WaitsAndReadsClockAfterLock) {
  const auto result = run_join({});
  EXPECT_EQ(result.code, "");
  EXPECT_EQ(result.events,
            Events({"lock", "wait", "clock", "find", "insert", "update"}));
}

TEST(Join, ReturnsCountAfterJoining) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, {});
  const auto transaction = connection.begin();
  const auto result = join(*transaction, 1, 2, clock, [] {});
  const auto& membership = std::get<Membership>(result);
  EXPECT_EQ(membership.guild_id, 1);
  EXPECT_EQ(membership.member_count, 10);
  EXPECT_EQ(membership.capacity, 30);
  EXPECT_TRUE(membership.joined_at == kStart);
}

TEST(Join, WaitsBeforeEveryConflict) {
  auto result = run_join({.member_count = 30, .in_guild = true});
  EXPECT_EQ(result.code, "already_in_guild");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find"}));

  result = run_join({.member_count = 30});
  EXPECT_EQ(result.code, "guild_full");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find"}));

  result = run_join({.has_conflict = true});
  EXPECT_EQ(result.code, "already_in_guild");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find", "insert"}));
}

TEST(Join, DoesNotWaitForUnknownGuild) {
  const auto result = run_join({.has_guild = false});
  EXPECT_EQ(result.code, "guild_not_found");
  EXPECT_EQ(result.events, Events({"lock"}));
}

struct HandlerResult {
  http::Response response;
  Events events;
};

// 処理を最後まで進める。ワーカーのあとに、もう一度待てば失敗にする。
HandlerResult run_join_handler(const State& state, const std::string& id) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, state);
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  exchange->parameters = {{"guild_id", id}};
  const server::Step first = join_handler(clock)(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
  const server::Step last = offload.work(connection)();
  return {.response = std::get<http::Response>(last.action),
          .events = std::move(events)};
}

TEST(JoinHandler, RespondsRightAfterCommit) {
  const auto result = run_join_handler({}, "1");
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(result.response.body),
            nlohmann::json({{"guild_id", 1},
                            {"member_count", 10},
                            {"capacity", 30},
                            {"joined_at", "2026-01-01T00:00:00.000Z"}}));
  EXPECT_EQ(result.events, Events({"clock", "authenticate", "lock", "clock",
                                   "find", "insert", "update", "commit"}));
}

TEST(JoinHandler, ChecksTokenThenIdThenGuildThenConflict) {
  const auto expired =
      run_join_handler({.token_expires_at = kStart, .has_guild = false}, "0");
  EXPECT_EQ(expired.response.status, 401);
  EXPECT_EQ(expired.events, Events({"clock", "authenticate"}));

  for (const std::string id : {"0", "01", "x", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    const auto invalid = run_join_handler({.has_guild = false}, id);
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(nlohmann::json::parse(invalid.response.body)["error"]["code"],
              "invalid_parameter");
    EXPECT_EQ(invalid.events, Events({"clock", "authenticate"}));
  }
  const auto missing = run_join_handler({.has_guild = false}, "7");
  EXPECT_EQ(missing.response.status, 404);
  EXPECT_EQ(nlohmann::json::parse(missing.response.body),
            nlohmann::json({{"error",
                             {{"code", "guild_not_found"},
                              {"message", "guild 7 was not found"}}}}));

  const auto full = run_join_handler({.member_count = 30}, "1");
  EXPECT_EQ(full.response.status, 409);
  EXPECT_EQ(nlohmann::json::parse(full.response.body)["error"]["code"],
            "guild_full");
  EXPECT_EQ(full.events,
            Events({"clock", "authenticate", "lock", "clock", "find"}));
}

struct DonateResult {
  // 寄付できたときは空
  std::string code;
  Events events;
};

DonateResult run_donate(const State& state, std::int64_t coins) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, state);
  const auto transaction = connection.begin();
  const auto result = donate(*transaction, 1, 2, coins,
                             [&events] { events.emplace_back("wait"); });
  const auto* error = std::get_if<http::Error>(&result);
  return {.code = error == nullptr ? "" : error->code,
          .events = std::move(events)};
}

TEST(Donate, LocksGuildThenWaitsThenLocksUser) {
  const auto result = run_donate({}, 30);
  EXPECT_EQ(result.code, "");
  EXPECT_EQ(result.events, Events({"lock", "wait", "member", "lock-user",
                                   "read-coins", "update", "update"}));
}

TEST(Donate, ReturnsBalancesAfterDonating) {
  Events events;
  FakeConnection connection(events, {});
  const auto transaction = connection.begin();
  const auto result = donate(*transaction, 1, 2, 30, [] {});
  const auto& donation = std::get<Donation>(result);
  EXPECT_EQ(donation.guild_id, 1);
  EXPECT_EQ(donation.donated_coins, 30);
  EXPECT_EQ(donation.shared_coins, 730);
  EXPECT_EQ(donation.coins, 70);
}

TEST(Donate, WaitsBeforeEveryConflict) {
  auto result = run_donate({.is_member = false}, 30);
  EXPECT_EQ(result.code, "not_a_member");
  EXPECT_EQ(result.events, Events({"lock", "wait", "member"}));

  result = run_donate({}, 101);
  EXPECT_EQ(result.code, "insufficient_coins");
  EXPECT_EQ(result.events,
            Events({"lock", "wait", "member", "lock-user", "read-coins"}));
}

TEST(Donate, DoesNotWaitForUnknownGuild) {
  const auto result = run_donate({.has_guild = false}, 30);
  EXPECT_EQ(result.code, "guild_not_found");
  EXPECT_EQ(result.events, Events({"lock"}));
}

// ギルドの ID と本文を取り違えると、応答の検査が失敗して気づける
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
HandlerResult run_donate_handler(const State& state, const std::string& id,
                                 const std::string& body,
                                 sim::Injection* injection = nullptr) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, state);
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  exchange->request.body = body;
  exchange->parameters = {{"guild_id", id}};
  if (injection != nullptr) {
    exchange->injection =
        std::make_shared<server::EndpointInjection>(*injection, "donations");
  }
  const server::Step first = donate_handler(clock)(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
  const server::Step last = offload.work(connection)();
  return {.response = std::get<http::Response>(last.action),
          .events = std::move(events)};
}

TEST(DonateHandler, RespondsRightAfterCommit) {
  const auto result = run_donate_handler({}, "1", R"({"coins":30})");
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(result.response.body),
            nlohmann::json({{"guild_id", 1},
                            {"donated_coins", 30},
                            {"shared_coins", 730},
                            {"coins", 70}}));
}

TEST(DonateHandler, RejectsInvalidRequestAfterAuthentication) {
  for (const std::string body :
       {R"({"coins":0})", R"({"coins":1000001})", R"({"coins":1.5})",
        R"({"coins":"1"})", R"({})", "x"}) {
    SCOPED_TRACE(body);
    const auto result = run_donate_handler({}, "1", body);
    EXPECT_EQ(result.response.status, 400);
    EXPECT_EQ(nlohmann::json::parse(result.response.body)["error"]["code"],
              "invalid_parameter");
    EXPECT_EQ(result.events, Events({"clock", "authenticate"}));
  }
  for (const std::string id : {"0", "x"}) {
    SCOPED_TRACE(id);
    EXPECT_EQ(run_donate_handler({}, id, R"({"coins":1})").response.status,
              400);
  }
  EXPECT_EQ(run_donate_handler({}, "1", R"({"coins":1000000})", nullptr)
                .response.status,
            422);
}

TEST(DonateHandler, IgnoresUnknownFields) {
  const auto expected = run_donate_handler({}, "1", R"({"coins":30})");
  const auto actual = run_donate_handler({}, "1", R"({"coins":30,"extra":1})");
  EXPECT_EQ(expected.response.status, 200);
  EXPECT_EQ(actual.response.status, expected.response.status);
  EXPECT_EQ(actual.response.body, expected.response.body);
  EXPECT_EQ(actual.events, expected.events);
}

TEST(DonateHandler, FailsBeforeLockOnlyForValidRequests) {
  sim::Random random;
  sim::Injection injection(random, {{"donations", {}}},
                           {{std::string(server::kDatabaseTarget), {}}});
  ASSERT_EQ(injection.change_target(server::kDatabaseTarget, {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  EXPECT_EQ(
      run_donate_handler({}, "1", R"({"coins":0})", &injection).response.status,
      400);
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 1);
  const auto failed = run_donate_handler({}, "1", R"({"coins":1})", &injection);
  EXPECT_EQ(failed.response.status, 500);
  EXPECT_EQ(failed.events, Events({"clock", "authenticate"}));
  EXPECT_EQ(
      run_donate_handler({}, "1", R"({"coins":1})", &injection).response.status,
      200);
}

TEST(GuildHandler, RejectsInvalidIdAfterAuthentication) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, {});
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  exchange->parameters = {{"guild_id", "0"}};
  const server::Step first = guild_handler(clock)(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kGeneral);
  const server::Step last = offload.work(connection)();
  EXPECT_EQ(std::get<http::Response>(last.action).status, 400);
  EXPECT_EQ(events, Events({"clock", "authenticate"}));
}

}  // namespace
}  // namespace ghost::guild
