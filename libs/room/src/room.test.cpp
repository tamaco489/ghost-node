#include "ghost/room/room.hpp"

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

namespace ghost::room {
namespace {

using namespace std::chrono_literals;
using Events = std::vector<std::string>;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

constexpr std::int64_t kRoomId = 7;
constexpr std::int64_t kUserId = 2;
const std::string kAddress = "game-03.example.internal:7777";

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

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kStart; }
};

// 処理が読む値。
struct State {
  sim::Clock::TimePoint token_expires_at = kEnd;
  bool has_room = true;
  std::int32_t capacity = 4;
  std::int32_t member_count = 1;
  bool in_room = false;
  // 参加者の行を足すときに、主キーとぶつかる
  bool has_conflict = false;
};

// 起きたことを順に記録し、state の値を返す接続。
class FakeConnection final : public db::Connection {
 public:
  FakeConnection(Events& events, const State& state)
      : events_(events), state_(state) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    events_.emplace_back("begin");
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
        if (!state_.has_room) {
          return {};
        }
        return {.rows = {{state_.capacity, state_.member_count}}};
      }
      if (sql.starts_with("SELECT room_id")) {
        events_.emplace_back("find");
        return state_.in_room ? db::Result{.rows = {{std::int64_t{9}}}}
                              : db::Result{};
      }
      if (sql.starts_with("INSERT INTO rooms")) {
        events_.emplace_back("insert_room");
        return {.rows = {{kRoomId}}};
      }
      if (sql.starts_with("INSERT INTO room_members")) {
        events_.emplace_back("insert_member");
        return state_.has_conflict ? db::Result{}
                                   : db::Result{.rows = {{kUserId}}};
      }
      if (sql.starts_with("SELECT owner_user_id")) {
        events_.emplace_back("read");
        if (!state_.has_room) {
          return {};
        }
        return {.rows = {{std::int64_t{1}, state_.capacity, kAddress, kStart}}};
      }
      if (sql.starts_with("SELECT m.user_id")) {
        events_.emplace_back("members");
        return {.rows = {{std::int64_t{1}, std::string("user-1"), kStart}}};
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

std::string code_of(const std::variant<Room, http::Error>& result) {
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? "" : error->code;
}

struct JoinResult {
  // 参加できたときは空
  std::string code;
  Events events;
};

JoinResult run_join(const State& state) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, state);
  const auto transaction = connection.begin();
  events.clear();
  const auto result = join(*transaction, kRoomId, kUserId, clock,
                           [&events] { events.emplace_back("wait"); });
  return {.code = code_of(result), .events = std::move(events)};
}

TEST(Join, WaitsAndReadsClockAfterLock) {
  const auto result = run_join({});
  EXPECT_EQ(result.code, "");
  EXPECT_EQ(result.events,
            Events({"lock", "wait", "clock", "find", "insert_member", "update",
                    "read", "members"}));
}

TEST(Join, WaitsBeforeEveryConflict) {
  auto result = run_join({.member_count = 4, .in_room = true});
  EXPECT_EQ(result.code, "already_in_room");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find"}));

  result = run_join({.member_count = 4});
  EXPECT_EQ(result.code, "room_full");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find"}));

  result = run_join({.has_conflict = true});
  EXPECT_EQ(result.code, "already_in_room");
  EXPECT_EQ(result.events,
            Events({"lock", "wait", "clock", "find", "insert_member"}));
}

TEST(Join, DoesNotWaitForUnknownRoom) {
  const auto result = run_join({.has_room = false});
  EXPECT_EQ(result.code, "room_not_found");
  EXPECT_EQ(result.events, Events({"lock"}));
}

TEST(CreateRoom, RejectsUserWhoJoinedMeanwhile) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, {.has_conflict = true});
  const auto transaction = connection.begin();
  const auto result = create_room(*transaction, kUserId, 4, kAddress, clock);
  EXPECT_EQ(code_of(result), "already_in_room");
  EXPECT_EQ(events, Events({"begin", "clock", "insert_room", "insert_member"}));
}

TEST(ServerAddress, PadsNumberToTwoDigits) {
  EXPECT_EQ(server_address(7), "game-07.example.internal:7777");
  EXPECT_EQ(server_address(16), "game-16.example.internal:7777");
}

struct HandlerResult {
  http::Response response;
  Events events;
};

// 処理を応答まで進める。ループのタイマーで待つ所は wait:<ミリ秒>、ワーカーに
// 渡す所は worker:<組> として記録する。
http::Response run_steps(server::Step step, db::Connection& connection,
                         Events& events) {
  while (true) {
    if (auto* response = std::get_if<http::Response>(&step.action)) {
      return std::move(*response);
    }
    if (auto* wait = std::get_if<server::Wait>(&step.action)) {
      events.push_back(
          "wait:" +
          std::to_string(
              std::chrono::duration_cast<std::chrono::milliseconds>(wait->delay)
                  .count()));
      step = wait->next();
      continue;
    }
    auto& offload = std::get<server::Offload>(step.action);
    events.push_back(
        "worker:" +
        std::string(offload.group == server::WorkerGroup::kContention
                        ? "contention"
                        : "general"));
    step = offload.work(connection)();
  }
}

// 注入の一覧。割り当ての遅延を 30ms、DB の障害の遅延を 20ms に固定する。
// エンドポイントの遅延は endpoint_delay にする。参加の処理は、この遅延を実際に
// 待つので、0 のままにする。
struct TestInjection {
  explicit TestInjection(std::chrono::milliseconds endpoint_delay = 0ms)
      : injection(random,
                  {{"rooms",
                    {.defaults = {.min_delay = endpoint_delay,
                                  .max_delay = endpoint_delay}}}},
                  {{std::string(kAllocatorTarget),
                    {.defaults = {.min_delay = 30ms, .max_delay = 30ms}}},
                   {std::string(server::kDatabaseTarget),
                    {.defaults = {.min_delay = 20ms, .max_delay = 20ms}}}}) {}

  sim::Random random;
  sim::Injection injection;
};

HandlerResult run_handler(const server::Handler& handler, const State& state,
                          server::Exchange request,
                          sim::Injection* injection = nullptr) {
  Events events;
  FakeConnection connection(events, state);
  auto exchange = std::make_shared<server::Exchange>(std::move(request));
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  if (injection != nullptr) {
    exchange->injection =
        std::make_shared<server::EndpointInjection>(*injection, "rooms");
  }
  http::Response response = run_steps(handler(exchange), connection, events);
  return {.response = std::move(response), .events = std::move(events)};
}

class CreateHandler : public ::testing::Test {
 protected:
  HandlerResult create(const State& state, std::string body,
                       sim::Injection* injection = nullptr) {
    server::Exchange request;
    request.request.body = std::move(body);
    return run_handler(handler_, state, std::move(request), injection);
  }

  const FixedClock clock_;
  sim::Random random_;
  const server::Handler handler_ = create_handler(clock_, random_);
};

TEST_F(CreateHandler, WaitsForAllocationOutsideTransaction) {
  TestInjection injection(10ms);
  const auto result = create({}, R"({"capacity":2})", &injection.injection);
  EXPECT_EQ(result.response.status, 201);
  // 割り当てと DB の障害は、どちらもトランザクションを終えてから、
  // ループのタイマーで待つ
  EXPECT_EQ(
      result.events,
      Events({"worker:general", "begin", "authenticate", "find", "commit",
              "wait:30", "wait:20", "worker:general", "begin", "insert_room",
              "insert_member", "read", "members", "commit", "wait:10"}));
  const auto body = nlohmann::json::parse(result.response.body);
  EXPECT_EQ(body["id"], kRoomId);
  EXPECT_EQ(body["owner_user_id"], 1);
  EXPECT_EQ(body["server_address"], kAddress);
  EXPECT_EQ(body["created_at"], "2026-01-01T00:00:00.000Z");
  EXPECT_EQ(body["members"],
            nlohmann::json({{{"user_id", 1},
                             {"name", "user-1"},
                             {"joined_at", "2026-01-01T00:00:00.000Z"}}}));
}

TEST_F(CreateHandler, ReadsCapacityWithDefault) {
  for (const std::string body :
       {"", "{}", R"({"other":1})", R"({"capacity":2})", R"({"capacity":8})"}) {
    SCOPED_TRACE(body);
    EXPECT_EQ(create({}, body).response.status, 201);
  }
  for (const std::string body :
       {R"({"capacity":1})", R"({"capacity":9})", R"({"capacity":"4"})",
        R"({"capacity":4.0})", R"({"capacity":null})", "[]", "x"}) {
    SCOPED_TRACE(body);
    const auto result = create({}, body);
    EXPECT_EQ(result.response.status, 400);
    EXPECT_EQ(nlohmann::json::parse(result.response.body)["error"]["code"],
              "invalid_parameter");
    EXPECT_EQ(result.events,
              Events({"worker:general", "begin", "authenticate"}));
  }
}

TEST_F(CreateHandler, RejectsUserInRoomWithoutAllocation) {
  TestInjection injection(10ms);
  const auto result = create({.in_room = true}, "", &injection.injection);
  EXPECT_EQ(result.response.status, 409);
  EXPECT_EQ(nlohmann::json::parse(result.response.body)["error"]["code"],
            "already_in_room");
  EXPECT_EQ(result.events,
            Events({"worker:general", "begin", "authenticate", "find"}));
}

TEST_F(CreateHandler, RejectsExpiredTokenFirst) {
  const auto result =
      create({.token_expires_at = kStart, .in_room = true}, "[]");
  EXPECT_EQ(result.response.status, 401);
  EXPECT_EQ(result.events, Events({"worker:general", "begin", "authenticate"}));
}

TEST_F(CreateHandler, ReturnsUnavailableWithoutCreatingWhenAllocationFails) {
  TestInjection injection(10ms);
  ASSERT_EQ(
      injection.injection.change_target(kAllocatorTarget, {.fail_next = 1}),
      sim::ChangeResult::kChanged);
  ASSERT_EQ(injection.injection.change_target(server::kDatabaseTarget,
                                              {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  const auto failed = create({}, "", &injection.injection);
  EXPECT_EQ(failed.response.status, 503);
  EXPECT_EQ(nlohmann::json::parse(failed.response.body)["error"]["code"],
            "room_server_unavailable");
  // 失敗でも、割り当てとエンドポイントの遅延は待つ。DB の障害は引かず、
  // ルームも足さない
  EXPECT_EQ(failed.events, Events({"worker:general", "begin", "authenticate",
                                   "find", "commit", "wait:30", "wait:10"}));
  EXPECT_EQ(injection.injection.fail_next(server::kDatabaseTarget), 1);
}

TEST_F(CreateHandler, FailsDatabaseOnlyForAllocatedRequests) {
  TestInjection injection(10ms);
  ASSERT_EQ(injection.injection.change_target(server::kDatabaseTarget,
                                              {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  EXPECT_EQ(
      create({}, R"({"capacity":1})", &injection.injection).response.status,
      400);
  EXPECT_EQ(create({.in_room = true}, "", &injection.injection).response.status,
            409);
  EXPECT_EQ(injection.injection.fail_next(server::kDatabaseTarget), 1);

  const auto failed = create({}, "", &injection.injection);
  EXPECT_EQ(failed.response.status, 500);
  // エンドポイントの遅延は待たない
  EXPECT_EQ(failed.events,
            Events({"worker:general", "begin", "authenticate", "find", "commit",
                    "wait:30", "wait:20", "worker:general", "begin"}));
  EXPECT_EQ(create({}, "", &injection.injection).response.status, 201);
}

TEST_F(CreateHandler, ReturnsConflictWhenUserJoinedDuringAllocation) {
  TestInjection injection(10ms);
  const auto result = create({.has_conflict = true}, "", &injection.injection);
  EXPECT_EQ(result.response.status, 409);
  EXPECT_EQ(nlohmann::json::parse(result.response.body)["error"]["code"],
            "already_in_room");
  // 2 つ目のトランザクションは確定せず、取り消したあとに待つ
  EXPECT_EQ(result.events,
            Events({"worker:general", "begin", "authenticate", "find", "commit",
                    "wait:30", "wait:20", "worker:general", "begin",
                    "insert_room", "insert_member", "wait:10"}));
}

HandlerResult run_join_handler(const State& state, const std::string& id,
                               sim::Injection* injection = nullptr) {
  const FixedClock clock;
  server::Exchange request;
  request.parameters = {{"room_id", id}};
  return run_handler(join_handler(clock), state, std::move(request), injection);
}

TEST(JoinHandler, RespondsWithStateRightAfterCommit) {
  const auto result = run_join_handler({}, "7");
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(result.response.body),
            nlohmann::json({{"id", kRoomId},
                            {"owner_user_id", 1},
                            {"capacity", 4},
                            {"members",
                             {{{"user_id", 1},
                               {"name", "user-1"},
                               {"joined_at", "2026-01-01T00:00:00.000Z"}}}},
                            {"server_address", kAddress},
                            {"created_at", "2026-01-01T00:00:00.000Z"}}));
  EXPECT_EQ(result.events, Events({"worker:contention", "begin", "authenticate",
                                   "lock", "find", "insert_member", "update",
                                   "read", "members", "commit"}));
}

TEST(JoinHandler, ChecksTokenThenIdThenRoomThenConflict) {
  const auto expired =
      run_join_handler({.token_expires_at = kStart, .has_room = false}, "0");
  EXPECT_EQ(expired.response.status, 401);

  for (const std::string id : {"0", "01", "x", "-1", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    const auto invalid = run_join_handler({.has_room = false}, id);
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(nlohmann::json::parse(invalid.response.body)["error"]["code"],
              "invalid_parameter");
    EXPECT_EQ(invalid.events,
              Events({"worker:contention", "begin", "authenticate"}));
  }
  const auto missing = run_join_handler({.has_room = false}, "9");
  EXPECT_EQ(missing.response.status, 404);
  EXPECT_EQ(nlohmann::json::parse(missing.response.body),
            nlohmann::json({{"error",
                             {{"code", "room_not_found"},
                              {"message", "room 9 was not found"}}}}));

  const auto full = run_join_handler({.member_count = 4}, "7");
  EXPECT_EQ(full.response.status, 409);
  EXPECT_EQ(nlohmann::json::parse(full.response.body)["error"]["code"],
            "room_full");
}

TEST(JoinHandler, FailsBeforeLockOnlyForValidRequests) {
  TestInjection injection;
  ASSERT_EQ(injection.injection.change_target(server::kDatabaseTarget,
                                              {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  EXPECT_EQ(run_join_handler({}, "0", &injection.injection).response.status,
            400);
  EXPECT_EQ(injection.injection.fail_next(server::kDatabaseTarget), 1);
  const auto failed = run_join_handler({}, "7", &injection.injection);
  EXPECT_EQ(failed.response.status, 500);
  // 障害の遅延は、認証のトランザクションを終えてから待つ
  EXPECT_EQ(failed.events,
            Events({"worker:contention", "begin", "authenticate", "wait:20"}));
  EXPECT_EQ(run_join_handler({}, "7", &injection.injection).response.status,
            200);
}

TEST(RoomHandler, ReadsStateAndRejectsInvalidId) {
  const FixedClock clock;
  const auto handler = room_handler(clock);
  const auto read = [&handler](const State& state, const std::string& id) {
    server::Exchange request;
    request.parameters = {{"room_id", id}};
    return run_handler(handler, state, std::move(request));
  };
  const auto found = read({}, "7");
  EXPECT_EQ(found.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(found.response.body)["server_address"],
            kAddress);
  // 行をロックしない
  EXPECT_EQ(found.events, Events({"worker:general", "begin", "authenticate",
                                  "read", "members", "commit", "wait:0"}));
  EXPECT_EQ(read({}, "0").response.status, 400);
  EXPECT_EQ(read({.has_room = false}, "9").response.status, 404);
}

TEST(RoomHandler, FailsDatabaseOnlyForValidRequests) {
  const FixedClock clock;
  TestInjection injection;
  ASSERT_EQ(injection.injection.change_target(server::kDatabaseTarget,
                                              {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  const auto read = [&](const std::string& id) {
    server::Exchange request;
    request.parameters = {{"room_id", id}};
    return run_handler(room_handler(clock), {}, std::move(request),
                       &injection.injection)
        .response.status;
  };
  EXPECT_EQ(read("x"), 400);
  EXPECT_EQ(read("7"), 500);
  EXPECT_EQ(read("7"), 200);
}

}  // namespace
}  // namespace ghost::room
