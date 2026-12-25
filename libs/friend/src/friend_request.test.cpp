#include "ghost/friend/friend_request.hpp"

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

namespace ghost::friends {
namespace {

using namespace std::chrono_literals;
using Events = std::vector<std::string>;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 1};
constexpr std::int64_t kRequestId = 9'000'000'000;

const std::string kBody = R"({"target_user_id":2})";

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

// 申請の処理が読む値。
struct State {
  sim::Clock::TimePoint token_expires_at = kNow + 1ms;
  bool has_target = true;
  bool is_friend = false;
  bool is_requested = false;
  // 相手のフレンドと、受け取った申請の合計
  std::int64_t total = kFriendLimit - 1;
};

// 起きたことを順に記録し、state の値を返す接続。
class FakeConnection final : public db::Connection {
 public:
  explicit FakeConnection(const State& state) : state_(state) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

  Events events;

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : events_(connection.events), state_(connection.state_) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      if (sql.find("access_token_expires_at") != std::string::npos) {
        events_.emplace_back("authenticate");
        return {.rows = {{state_.token_expires_at}}};
      }
      if (sql.find("FOR UPDATE") != std::string::npos) {
        events_.emplace_back("lock");
        return rows_if(state_.has_target);
      }
      if (sql.find("count(*)") != std::string::npos) {
        events_.emplace_back("count");
        return {.rows = {{state_.total}}};
      }
      if (sql.starts_with("INSERT")) {
        events_.emplace_back("insert");
        return {.rows = {{kRequestId}}};
      }
      if (sql.find("FROM friendships") != std::string::npos) {
        events_.emplace_back("find friend");
        return rows_if(state_.is_friend);
      }
      events_.emplace_back("find request");
      return rows_if(state_.is_requested);
    }
    void commit() override { events_.emplace_back("commit"); }

   private:
    static db::Result rows_if(bool found) {
      return found ? db::Result{.rows = {{1}}} : db::Result{};
    }

    Events& events_;
    const State& state_;
  };

  State state_;
};

struct HandlerResult {
  http::Response response;
  // 応答の前に、注入する遅延の待ちを挟んだか
  bool waited;
  Events events;
};

// user-1 から body を送り、処理を最後まで進める。injection を渡すと、DB の
// 障害を掛ける。
HandlerResult run_handler(const State& state, const std::string& body,
                          sim::Injection* injection = nullptr) {
  const FixedClock clock;
  FakeConnection connection(state);
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-1"}};
  exchange->request.body = body;
  if (injection != nullptr) {
    exchange->injection = std::make_shared<server::EndpointInjection>(
        *injection, "friend_requests");
  }
  server::Step step = friend_request_handler(clock)(exchange);
  bool waited = false;
  while (!std::holds_alternative<http::Response>(step.action)) {
    if (const auto* offload = std::get_if<server::Offload>(&step.action)) {
      EXPECT_EQ(offload->group, server::WorkerGroup::kGeneral);
      server::Step next = offload->work(connection)();
      step = std::move(next);
    } else {
      waited = true;
      server::Step next = std::get<server::Wait>(step.action).next();
      step = std::move(next);
    }
  }
  return {.response = std::get<http::Response>(step.action),
          .waited = waited,
          .events = std::move(connection.events)};
}

TEST(FriendRequestHandler, WaitsAfterCommitAndResponds) {
  const auto result = run_handler({}, kBody);
  EXPECT_EQ(result.response.status, 201);
  EXPECT_EQ(nlohmann::json::parse(result.response.body),
            nlohmann::json({{"request_id", kRequestId},
                            {"target_user_id", 2},
                            {"status", "pending"},
                            {"created_at", "2026-01-01T00:00:00.000Z"}}));
  EXPECT_TRUE(result.waited);
  EXPECT_EQ(result.events,
            Events({"authenticate", "lock", "find friend", "find request",
                    "count", "insert", "commit"}));
}

// 後ろの条件も満たす状態で、先に確かめるほうのエラーを返すか。404 では待たず、
// 409 と 422 では、ロックを放したあとに待つか
TEST(FriendRequestHandler, ChecksInOrderAndWaitsExceptForMissingTarget) {
  struct Case {
    State state;
    int status;
    std::string code;
    std::string message;
    bool waited;
    Events events;
  };
  const std::vector<Case> cases = {
      {{.has_target = false,
        .is_friend = true,
        .is_requested = true,
        .total = kFriendLimit},
       404,
       "user_not_found",
       "user 2 was not found",
       false,
       {"authenticate", "lock"}},
      {{.is_friend = true, .is_requested = true, .total = kFriendLimit},
       409,
       "already_friends",
       "user 2 is already a friend",
       true,
       {"authenticate", "lock", "find friend", "commit"}},
      {{.is_requested = true, .total = kFriendLimit},
       409,
       "already_requested",
       "user 2 already has a request from the user",
       true,
       {"authenticate", "lock", "find friend", "find request", "commit"}},
      {{.total = kFriendLimit},
       422,
       "friend_limit_reached",
       "user 2 has reached the friend limit",
       true,
       {"authenticate", "lock", "find friend", "find request", "count",
        "commit"}},
  };
  for (const Case& expected : cases) {
    SCOPED_TRACE(expected.code);
    const auto result = run_handler(expected.state, kBody);
    EXPECT_EQ(result.response.status, expected.status);
    EXPECT_EQ(nlohmann::json::parse(result.response.body),
              nlohmann::json({{"error",
                               {{"code", expected.code},
                                {"message", expected.message}}}}));
    EXPECT_EQ(result.waited, expected.waited);
    EXPECT_EQ(result.events, expected.events);
  }
}

TEST(FriendRequestHandler, RejectsInvalidTargetBeforeLock) {
  for (const std::string body :
       {"", "[]", "{}", R"({"target_user_id":null})", R"({"target_user_id":0})",
        R"({"target_user_id":-1})", R"({"target_user_id":"2"})",
        R"({"target_user_id":2.0})",
        R"({"target_user_id":9223372036854775808})",
        // 自分
        R"({"target_user_id":1})"}) {
    SCOPED_TRACE(body);
    const auto result = run_handler({}, body);
    EXPECT_EQ(result.response.status, 400);
    EXPECT_EQ(nlohmann::json::parse(result.response.body)["error"]["code"],
              "invalid_parameter");
    EXPECT_FALSE(result.waited);
    EXPECT_EQ(result.events, Events({"authenticate"}));
  }
}

TEST(FriendRequestHandler, ChecksTokenBeforeBody) {
  for (const std::string body : {"", R"({"target_user_id":1})"}) {
    SCOPED_TRACE(body);
    const auto result = run_handler({.token_expires_at = kNow}, body);
    EXPECT_EQ(result.response.status, 401);
    EXPECT_EQ(result.events, Events({"authenticate"}));
  }
}

// DB の障害は、本文を確かめたあと、相手の行をロックする前に引くか
TEST(FriendRequestHandler, FailsBeforeLockOnlyForValidRequests) {
  sim::Random random;
  sim::Injection injection(random, {{"friend_requests", {}}},
                           {{std::string(server::kDatabaseTarget), {}}});
  ASSERT_EQ(injection.change_target(server::kDatabaseTarget, {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  EXPECT_EQ(
      run_handler({}, R"({"target_user_id":1})", &injection).response.status,
      400);
  EXPECT_EQ(run_handler({.token_expires_at = kNow}, kBody, &injection)
                .response.status,
            401);
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 1);
  const auto failed = run_handler({}, kBody, &injection);
  EXPECT_EQ(failed.response.status, 500);
  EXPECT_EQ(nlohmann::json::parse(failed.response.body)["error"]["code"],
            "internal_error");
  EXPECT_FALSE(failed.waited);
  EXPECT_EQ(failed.events, Events({"authenticate"}));
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 0);
  const auto succeeded = run_handler({}, kBody, &injection);
  EXPECT_EQ(succeeded.response.status, 201);
  EXPECT_EQ(succeeded.events,
            Events({"authenticate", "lock", "find friend", "find request",
                    "count", "insert", "commit"}));
}

}  // namespace
}  // namespace ghost::friends
