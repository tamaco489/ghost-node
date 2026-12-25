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
