#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/metrics.hpp"
#include "support/request.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"
#include "support/wait_until.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

const std::string kCreateEndpoint = "POST /v1/rooms";
const std::string kJoinEndpoint = "POST /v1/rooms/{room_id}/join";

constexpr const char* kAllocatorErrors =
  R"(ghost_node_fault_injections_total{target="room_allocator",kind="error"})";

constexpr std::int64_t kUser = kRoomUsers.first;
constexpr std::int64_t kSecondUser = kRoomUsers.first + 1;
constexpr std::int64_t kThirdUser = kRoomUsers.first + 2;

constexpr const char* kAcceptedConnections =
  "ghost_node_http_connections_accepted_total";

// サーバーの共通用のワーカーの数 (16 本) より多い、割り当てを待たせる作成の数
constexpr std::int64_t kPendingCreations = 16 + 4;

// どのルームの番号とも重ならない番号
const std::string kMissingRoom = "999999999999";

HttpRequest create_request(std::int64_t user_id, std::string body = "") {
  return authorized_request(user_id, "POST", "/v1/rooms", std::move(body));
}

HttpRequest join_request(std::int64_t user_id, const std::string& room) {
  return authorized_request(user_id, "POST", "/v1/rooms/" + room + "/join");
}

HttpRequest state_request(std::int64_t user_id, const std::string& room) {
  return authorized_request(user_id, "GET", "/v1/rooms/" + room);
}

struct TimedOutcome {
  std::string outcome;
  SteadyClock::duration elapsed{};
};

TimedOutcome send_timed(HttpClient& client, const HttpRequest& request) {
  const SteadyClock::time_point start = SteadyClock::now();
  std::string outcome = outcome_of(client.send(request));
  return {.outcome = std::move(outcome), .elapsed = SteadyClock::now() - start};
}

class Rooms : public ScenarioTest {
 protected:
  int put_allocator(const nlohmann::json& fields) {
    nlohmann::json body = fields;
    body["target"] = "room_allocator";
    return put(admin_, "/admin/faults", body.dump()).status;
  }

  // user_id のユーザーがルームを作り、その番号を返す。作れなければ空を返す。
  std::string create(std::int64_t user_id, int capacity) {
    const HttpResponse created = load_.send(
      create_request(user_id, nlohmann::json({{"capacity", capacity}}).dump())
    );
    EXPECT_EQ(created.status, 201) << created.body;
    if (created.status != 201) {
      return "";
    }
    return std::to_string(created.json().at("id").get<std::int64_t>());
  }

  std::int64_t rooms_of(std::int64_t owner) {
    return database_.integer(
      "SELECT count(*) FROM rooms WHERE owner_user_id = " +
      std::to_string(owner)
    );
  }

  std::int64_t member_rows(const std::string& room) {
    return database_.integer(
      "SELECT count(*) FROM room_members WHERE room_id = " + room
    );
  }

  std::int64_t member_count(const std::string& room) {
    return database_.integer(
      "SELECT member_count FROM rooms WHERE id = " + room
    );
  }

  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(Rooms, CreatesWithDefaultCapacityAndReadsState) {
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  const HttpResponse created = load_.send(create_request(kUser));
  ASSERT_EQ(created.status, 201) << created.body;
  EXPECT_EQ(created.header("content-type"), "application/json");
  const nlohmann::json room = created.json();
  EXPECT_GT(room.at("id").get<std::int64_t>(), 0);
  EXPECT_EQ(room.at("owner_user_id"), kUser);
  EXPECT_EQ(room.at("capacity"), 4);
  EXPECT_EQ(room.at("created_at"), "2030-01-02T03:04:05.678Z");
  EXPECT_TRUE(
    std::regex_match(
      room.at("server_address").get<std::string>(),
      std::regex(R"(game-\d\d\.example\.internal:7777)")
    )
  ) << room.at("server_address");
  ASSERT_EQ(room.at("members").size(), 1U);
  EXPECT_EQ(room.at("members")[0]["user_id"], kUser);
  EXPECT_FALSE(room.at("members")[0]["name"].get<std::string>().empty());
  EXPECT_EQ(room.at("members")[0]["joined_at"], "2030-01-02T03:04:05.678Z");
  EXPECT_EQ(room.size(), 6U);

  const std::string id = std::to_string(room.at("id").get<std::int64_t>());
  const HttpResponse state = load_.send(state_request(kSecondUser, id));
  ASSERT_EQ(state.status, 200) << state.body;
  EXPECT_EQ(state.json(), room);
  EXPECT_EQ(member_count(id), 1);
  EXPECT_EQ(member_rows(id), 1);
}

TEST_F(Rooms, RejectsInvalidJoinRequest) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  const HttpResponse unauthorized =
    load_.send(without_token(join_request(kSecondUser, "0")));
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(is_error(
    load_.send(join_request(kSecondUser, "0")), 400, "invalid_parameter"
  ));
  const HttpResponse missing =
    load_.send(join_request(kSecondUser, kMissingRoom));
  EXPECT_TRUE(is_error(missing, 404, "room_not_found"));
  EXPECT_EQ(
    missing.json()["error"]["message"],
    "room " + kMissingRoom + " was not found"
  );
  EXPECT_EQ(member_rows(id), 1);
}

TEST_F(Rooms, RejectsInvalidStateRequest) {
  const HttpResponse unauthorized =
    load_.send(without_token(state_request(kSecondUser, "0")));
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(is_error(
    load_.send(state_request(kSecondUser, "0")), 400, "invalid_parameter"
  ));
  const HttpResponse missing =
    load_.send(state_request(kSecondUser, kMissingRoom));
  EXPECT_TRUE(is_error(missing, 404, "room_not_found"));
  EXPECT_EQ(
    missing.json()["error"]["message"],
    "room " + kMissingRoom + " was not found"
  );
}

TEST_F(Rooms, RejectsInvalidCreateRequest) {
  EXPECT_TRUE(is_error(
    load_.send(without_token(create_request(kSecondUser))), 401, "unauthorized"
  ));
  EXPECT_TRUE(is_error(
    load_.send(create_request(kSecondUser, R"({"capacity":9})")), 400,
    "invalid_parameter"
  ));
  EXPECT_EQ(rooms_of(kSecondUser), 0);
}

TEST_F(Rooms, FailsOnceWithoutCreatingWhenAllocationFails) {
  const std::int64_t before = MetricsSnapshot(admin_).value(kAllocatorErrors);
  ASSERT_EQ(put_allocator({{"fail_next", 1}}), 200);
  const HttpResponse failed = load_.send(create_request(kUser));
  EXPECT_TRUE(is_error(failed, 503, "room_server_unavailable"));
  EXPECT_EQ(rooms_of(kUser), 0);
  EXPECT_EQ(
    database_.integer(
      "SELECT count(*) FROM room_members WHERE user_id = " +
      std::to_string(kUser)
    ),
    0
  );
  EXPECT_EQ(MetricsSnapshot(admin_).value(kAllocatorErrors) - before, 1);

  EXPECT_EQ(load_.send(create_request(kUser)).status, 201);
  EXPECT_EQ(rooms_of(kUser), 1);
}

TEST_F(Rooms, FillsRoomOfTwo) {
  const std::string id = create(kUser, 2);
  ASSERT_FALSE(id.empty());
  const HttpResponse joined = load_.send(join_request(kSecondUser, id));
  ASSERT_EQ(joined.status, 200) << joined.body;
  EXPECT_EQ(joined.json(), load_.send(state_request(kUser, id)).json());
  const nlohmann::json members = joined.json().at("members");
  ASSERT_EQ(members.size(), 2U);
  EXPECT_EQ(members[0]["user_id"], kUser);
  EXPECT_EQ(members[1]["user_id"], kSecondUser);

  EXPECT_TRUE(
    is_error(load_.send(join_request(kThirdUser, id)), 409, "room_full")
  );
  EXPECT_EQ(member_count(id), 2);
  EXPECT_EQ(member_rows(id), 2);
}

TEST_F(Rooms, RecordsTimeOfJoin) {
  const std::string id = create(kUser, 2);
  ASSERT_FALSE(id.empty());
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  const HttpResponse joined = load_.send(join_request(kSecondUser, id));
  ASSERT_EQ(joined.status, 200) << joined.body;
  EXPECT_EQ(
    joined.json().at("members").at(1).at("joined_at"),
    "2030-01-02T03:04:05.678Z"
  );
}

TEST_F(Rooms, RejectsUserAlreadyInRoom) {
  const std::string first = create(kUser, 4);
  const std::string second = create(kSecondUser, 4);
  ASSERT_FALSE(first.empty());
  ASSERT_FALSE(second.empty());
  // 割り当ての前に分かるので、割り当てを待たない
  ASSERT_EQ(
    put_allocator({{"latency_ms", {{"min", 3000}, {"max", 3000}}}}), 200
  );
  const SteadyClock::time_point start = SteadyClock::now();
  EXPECT_TRUE(
    is_error(load_.send(create_request(kUser)), 409, "already_in_room")
  );
  EXPECT_LT(SteadyClock::now() - start, 3000ms);
  EXPECT_TRUE(
    is_error(load_.send(join_request(kUser, second)), 409, "already_in_room")
  );
  EXPECT_TRUE(
    is_error(load_.send(join_request(kUser, first)), 409, "already_in_room")
  );
  EXPECT_EQ(rooms_of(kUser), 1);
  EXPECT_EQ(member_rows(first), 1);
  EXPECT_EQ(member_rows(second), 1);
}

TEST_F(Rooms, WaitsByDefaultForAllocation) {
  ASSERT_NO_FATAL_FAILURE(reset_state({"faults"}));
  const SteadyClock::time_point start = SteadyClock::now();
  EXPECT_EQ(load_client().send(create_request(kUser)).status, 201);
  EXPECT_GE(SteadyClock::now() - start, 100ms);
}

TEST_F(Rooms, AddsEndpointDelayWhenAllocationFails) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kCreateEndpoint, 300ms));
  ASSERT_EQ(
    put_allocator(
      {{"latency_ms", {{"min", 200}, {"max", 200}}}, {"fail_next", 1}}
    ),
    200
  );
  const TimedOutcome failed = send_timed(load_, create_request(kUser));
  EXPECT_EQ(failed.outcome, "503 room_server_unavailable");
  EXPECT_GE(failed.elapsed, 500ms);
}

// 同じユーザーの 2 件が、どちらも割り当てを待っている間は、まだルームにいない。
// 先に確定した 1 件だけが 201 になり、残りは割り当てのあとの 409 になる
TEST_F(Rooms, AddsEndpointDelayWhenUserJoinsDuringAllocation) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kCreateEndpoint, 500ms));
  // 混んだ環境でも、2 件が割り当ての待ちで重なる長さにする
  ASSERT_EQ(
    put_allocator({{"latency_ms", {{"min", 2000}, {"max", 2000}}}}), 200
  );
  const SteadyClock::time_point start = SteadyClock::now();
  ConcurrentRequests creations(std::vector(2, create_request(kUser)));
  EXPECT_TRUE(wait_until([&] { return creations.completed() > 0; }));
  // 先に返ったほうが待っていれば、2 件とも待っている
  EXPECT_GE(SteadyClock::now() - start, 2500ms);
  EXPECT_EQ(
    count_outcomes(creations.wait()),
    OutcomeCounts({{"201", 1}, {"409 already_in_room", 1}})
  );
  // 409 になった作成のルームは残らない
  EXPECT_EQ(rooms_of(kUser), 1);
}

TEST_F(Rooms, DoesNotWaitBeforeAllocationOrForDatabaseFault) {
  ASSERT_FALSE(create(kUser, 4).empty());
  ASSERT_NO_FATAL_FAILURE(set_latency(kCreateEndpoint, 3000ms));
  const TimedOutcome in_room = send_timed(load_, create_request(kUser));
  EXPECT_EQ(in_room.outcome, "409 already_in_room");
  EXPECT_LT(in_room.elapsed, 2000ms);

  ASSERT_NO_FATAL_FAILURE(fail_next_database());
  const TimedOutcome failed = send_timed(load_, create_request(kSecondUser));
  EXPECT_EQ(failed.outcome, "500 internal_error");
  EXPECT_LT(failed.elapsed, 2000ms);
}

// 時間ではなく順番で確かめる。
// ワーカーの数より多くの作成が割り当てを待っている間に、
// DB を使うほかの処理が終わるか
TEST_F(Rooms, WaitsForAllocationWithoutHoldingWorkers) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  ASSERT_EQ(
    put_allocator({{"latency_ms", {{"min", 5000}, {"max", 5000}}}}), 200
  );
  const std::int64_t accepted_before =
    MetricsSnapshot(admin_).value(kAcceptedConnections);
  std::vector<HttpRequest> requests;
  requests.reserve(kPendingCreations);
  for (std::int64_t i = 0; i < kPendingCreations; ++i) {
    requests.push_back(create_request(kConcurrentUsers.first + i));
  }
  ConcurrentRequests pending(std::move(requests));
  // すべての接続が受け付けられ、割り当ての待ちに入るまで待つ
  EXPECT_TRUE(wait_until([this, accepted_before] {
    return MetricsSnapshot(admin_).value(kAcceptedConnections) -
             accepted_before >=
           kPendingCreations;
  }));

  // ワーカーと接続が空いていれば、待ちが終わる前に DB を使う処理も進む
  const SteadyClock::time_point start = SteadyClock::now();
  EXPECT_EQ(load_.send(state_request(kSecondUser, id)).status, 200);
  EXPECT_LT(SteadyClock::now() - start, 2500ms);
  EXPECT_EQ(pending.completed(), 0);

  EXPECT_EQ(
    count_outcomes(pending.wait()),
    OutcomeCounts({{"201", static_cast<int>(kPendingCreations)}})
  );
}

TEST_F(Rooms, WaitsByDefaultWhenJoining) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  ASSERT_NO_FATAL_FAILURE(reset_state({"latency"}));
  const SteadyClock::time_point start = SteadyClock::now();
  EXPECT_EQ(load_.send(join_request(kSecondUser, id)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 5ms);
}

TEST_F(Rooms, WaitsInLockEvenWhenFull) {
  const std::string id = create(kUser, 2);
  ASSERT_FALSE(id.empty());
  ASSERT_NO_FATAL_FAILURE(set_latency(kJoinEndpoint, 100ms, 100ms));
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  const SteadyClock::time_point start = SteadyClock::now();
  EXPECT_EQ(
    count_outcomes(send_together(
      {join_request(kSecondUser, id), join_request(kThirdUser, id),
       join_request(kRoomUsers.first + 3, id)}
    )),
    OutcomeCounts({{"200", 1}, {"409 room_full", 2}})
  );
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(Rooms, KeepsCapacityWhenFiftyJoinConcurrently) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kJoinEndpoint, 1ms, 2ms));
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"rooms"}));
    const std::string id = create(kUser, 8);
    ASSERT_FALSE(id.empty());
    std::vector<HttpRequest> requests;
    requests.reserve(50);
    for (std::int64_t i = 0; i < 50; ++i) {
      requests.push_back(join_request(kConcurrentUsers.first + i, id));
    }
    EXPECT_EQ(
      count_outcomes(send_together(requests)),
      OutcomeCounts({{"200", 7}, {"409 room_full", 43}})
    );
    EXPECT_EQ(member_count(id), 8);
    EXPECT_EQ(member_rows(id), 8);
    const nlohmann::json state = load_.send(state_request(kUser, id)).json();
    EXPECT_EQ(state.at("members").size(), 8U);
  }
}

TEST_F(Rooms, FailsDatabaseOnlyAfterValidRequests) {
  ASSERT_NO_FATAL_FAILURE(fail_next_database());
  EXPECT_EQ(load_.send(create_request(kUser, R"({"capacity":1})")).status, 400);
  EXPECT_EQ(load_.send(join_request(kUser, "0")).status, 400);
  EXPECT_EQ(load_.send(state_request(kUser, "x")).status, 400);
  EXPECT_TRUE(
    is_error(load_.send(create_request(kUser)), 500, "internal_error")
  );
  EXPECT_EQ(rooms_of(kUser), 0);
  EXPECT_EQ(load_.send(create_request(kUser)).status, 201);
}

TEST_F(Rooms, ResetRemovesRoomsAndMembers) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  ASSERT_EQ(load_.send(join_request(kSecondUser, id)).status, 200);

  ASSERT_NO_FATAL_FAILURE(reset_state({"rooms"}));
  EXPECT_EQ(database_.integer("SELECT count(*) FROM rooms"), 0);
  EXPECT_EQ(database_.integer("SELECT count(*) FROM room_members"), 0);
  EXPECT_TRUE(
    is_error(load_.send(state_request(kUser, id)), 404, "room_not_found")
  );
  EXPECT_EQ(load_.send(create_request(kUser)).status, 201);
}

}  // namespace
}  // namespace ghost::scenario
