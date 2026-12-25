#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <latch>
#include <map>
#include <nlohmann/json.hpp>
#include <numeric>
#include <regex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/metrics.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

const std::string kJoinEndpoint = "POST /v1/rooms/{room_id}/join";

constexpr auto kAllocatorErrors =
    R"(ghost_node_fault_injections_total{target="room_allocator",kind="error"})";

constexpr std::int64_t kUser = kRoomUsers.first;
constexpr std::int64_t kSecondUser = kRoomUsers.first + 1;
constexpr std::int64_t kThirdUser = kRoomUsers.first + 2;

constexpr auto kAcceptedConnections =
    "ghost_node_http_connections_accepted_total";

// サーバーの共通用のワーカーの数 (16 本) より多い、割り当てを待たせる作成の数
constexpr std::int64_t kPendingCreations = 16 + 4;

// どのルームの番号とも重ならない番号
const std::string kMissingRoom = "999999999999";

HttpRequest request(std::string method, std::int64_t user_id, std::string path,
                    std::string body = "") {
  return {
      .method = std::move(method),
      .path = std::move(path),
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}},
      .body = std::move(body)};
}

HttpRequest create_request(std::int64_t user_id, std::string body = "") {
  return request("POST", user_id, "/v1/rooms", std::move(body));
}

HttpRequest join_request(std::int64_t user_id, const std::string& room) {
  return request("POST", user_id, "/v1/rooms/" + room + "/join");
}

HttpRequest state_request(std::int64_t user_id, const std::string& room) {
  return request("GET", user_id, "/v1/rooms/" + room);
}

// 結果 (2xx の数字、または 4xx と 5xx の数字と code) ごとの件数。
using Counts = std::map<std::string, int>;

std::string outcome_of(const HttpResponse& response) {
  std::string status = std::to_string(response.status);
  if (response.status < 300) {
    return status;
  }
  return status + " " +
         response.json().at("error").at("code").get<std::string>();
}

// requests を、それぞれ別の接続で同時に送り、結果を同じ順に返す。
std::vector<std::string> send_concurrently(
    const std::vector<HttpRequest>& requests) {
  std::vector<std::string> outcomes(requests.size());
  std::latch ready(static_cast<std::ptrdiff_t>(requests.size()));
  {
    std::vector<std::jthread> threads;
    threads.reserve(requests.size());
    for (std::size_t i = 0; i < requests.size(); ++i) {
      threads.emplace_back([&, i] {
        ready.arrive_and_wait();
        try {
          outcomes.at(i) = outcome_of(load_client().send(requests.at(i)));
        } catch (const std::exception& error) {
          outcomes.at(i) = error.what();
        }
      });
    }
  }
  return outcomes;
}

Counts count(const std::vector<std::string>& outcomes) {
  Counts counts;
  for (const std::string& outcome : outcomes) {
    ++counts[outcome];
  }
  return counts;
}

// done が true を返すまで待つ。期限までに返さなければ false を返す。
bool wait_until(const std::function<bool()>& done) {
  const auto deadline = SteadyClock::now() + 20s;
  while (!done()) {
    if (SteadyClock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

struct TimedOutcome {
  std::string outcome;
  SteadyClock::duration elapsed{};
};

TimedOutcome send_timed(HttpClient& client, const HttpRequest& request) {
  const auto start = SteadyClock::now();
  std::string outcome = outcome_of(client.send(request));
  return {.outcome = std::move(outcome), .elapsed = SteadyClock::now() - start};
}

class RoomScenario : public ScenarioTest {
 protected:
  int put_create_latency(int milliseconds) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", "POST /v1/rooms"},
                               {"min_ms", milliseconds},
                               {"max_ms", milliseconds}})
                   .dump())
        .status;
  }

  int put_join_latency(int min_ms, int max_ms) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", kJoinEndpoint},
                               {"min_ms", min_ms},
                               {"max_ms", max_ms}})
                   .dump())
        .status;
  }

  int put_allocator(const nlohmann::json& fields) {
    nlohmann::json body = fields;
    body["target"] = "room_allocator";
    return put(admin_, "/admin/faults", body.dump()).status;
  }

  // user_id のユーザーがルームを作り、その番号を返す。作れなければ空を返す。
  std::string create(std::int64_t user_id, int capacity) {
    const HttpResponse created = load_.send(create_request(
        user_id, nlohmann::json({{"capacity", capacity}}).dump()));
    EXPECT_EQ(created.status, 201) << created.body;
    if (created.status != 201) {
      return "";
    }
    return std::to_string(created.json().at("id").get<std::int64_t>());
  }

  std::int64_t rooms_of(std::int64_t owner) {
    return database_.integer(
        "SELECT count(*) FROM rooms WHERE owner_user_id = " +
        std::to_string(owner));
  }

  std::int64_t member_rows(const std::string& room) {
    return database_.integer(
        "SELECT count(*) FROM room_members WHERE room_id = " + room);
  }

  std::int64_t member_count(const std::string& room) {
    return database_.integer("SELECT member_count FROM rooms WHERE id = " +
                             room);
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(RoomScenario, CreatesWithDefaultCapacityAndReadsState) {
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-02T03:04:05.678Z"})")
                .status,
            200);
  const HttpResponse created = load_.send(create_request(kUser));
  ASSERT_EQ(created.status, 201) << created.body;
  EXPECT_EQ(created.header("content-type"), "application/json");
  const nlohmann::json room = created.json();
  EXPECT_GT(room.at("id").get<std::int64_t>(), 0);
  EXPECT_EQ(room.at("owner_user_id"), kUser);
  EXPECT_EQ(room.at("capacity"), 4);
  EXPECT_EQ(room.at("created_at"), "2030-01-02T03:04:05.678Z");
  EXPECT_TRUE(
      std::regex_match(room.at("server_address").get<std::string>(),
                       std::regex(R"(game-\d\d\.example\.internal:7777)")))
      << room.at("server_address");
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

TEST_F(RoomScenario, RejectsInvalidRequest) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  for (const auto& make : {+[](std::int64_t user, const std::string& room) {
                             return join_request(user, room);
                           },
                           +[](std::int64_t user, const std::string& room) {
                             return state_request(user, room);
                           }}) {
    HttpRequest without_token = make(kSecondUser, "0");
    without_token.headers.clear();
    const HttpResponse unauthorized = load_.send(without_token);
    EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
    EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
    for (const std::string room : {"0", "x", "-1", "01"}) {
      SCOPED_TRACE(room);
      EXPECT_TRUE(is_error(load_.send(make(kSecondUser, room)), 400,
                           "invalid_parameter"));
    }
    const HttpResponse missing = load_.send(make(kSecondUser, kMissingRoom));
    EXPECT_TRUE(is_error(missing, 404, "room_not_found"));
    EXPECT_EQ(missing.json()["error"]["message"],
              "room " + kMissingRoom + " was not found");
  }

  HttpRequest without_token = create_request(kSecondUser);
  without_token.headers.clear();
  EXPECT_TRUE(is_error(load_.send(without_token), 401, "unauthorized"));
  for (const std::string body :
       {R"({"capacity":1})", R"({"capacity":9})", R"({"capacity":"4"})",
        R"({"capacity":null})", "[]"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(is_error(load_.send(create_request(kSecondUser, body)), 400,
                         "invalid_parameter"));
  }
  EXPECT_EQ(rooms_of(kSecondUser), 0);
  EXPECT_EQ(member_rows(id), 1);
}

TEST_F(RoomScenario, FailsOnceWithoutCreatingWhenAllocationFails) {
  const auto before = MetricsSnapshot(admin_).value(kAllocatorErrors);
  ASSERT_EQ(put_allocator({{"fail_next", 1}}), 200);
  const HttpResponse failed = load_.send(create_request(kUser));
  EXPECT_TRUE(is_error(failed, 503, "room_server_unavailable"));
  EXPECT_EQ(rooms_of(kUser), 0);
  EXPECT_EQ(
      database_.integer("SELECT count(*) FROM room_members WHERE user_id = " +
                        std::to_string(kUser)),
      0);
  EXPECT_EQ(MetricsSnapshot(admin_).value(kAllocatorErrors) - before, 1);

  EXPECT_EQ(load_.send(create_request(kUser)).status, 201);
  EXPECT_EQ(rooms_of(kUser), 1);
}

TEST_F(RoomScenario, FillsRoomOfTwo) {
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
      is_error(load_.send(join_request(kThirdUser, id)), 409, "room_full"));
  EXPECT_EQ(member_count(id), 2);
  EXPECT_EQ(member_rows(id), 2);
}

TEST_F(RoomScenario, RejectsUserAlreadyInRoom) {
  const std::string first = create(kUser, 4);
  const std::string second = create(kSecondUser, 4);
  ASSERT_FALSE(first.empty());
  ASSERT_FALSE(second.empty());
  // 割り当ての前に分かるので、割り当てを待たない
  ASSERT_EQ(put_allocator({{"latency_ms", {{"min", 3000}, {"max", 3000}}}}),
            200);
  const auto start = SteadyClock::now();
  EXPECT_TRUE(
      is_error(load_.send(create_request(kUser)), 409, "already_in_room"));
  EXPECT_LT(SteadyClock::now() - start, 3000ms);
  EXPECT_TRUE(is_error(load_.send(join_request(kUser, second)), 409,
                       "already_in_room"));
  EXPECT_TRUE(
      is_error(load_.send(join_request(kUser, first)), 409, "already_in_room"));
  EXPECT_EQ(rooms_of(kUser), 1);
  EXPECT_EQ(member_rows(first), 1);
  EXPECT_EQ(member_rows(second), 1);
}

TEST_F(RoomScenario, WaitsForAllocationByDefault) {
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .body = R"({"targets":["faults"]})"})
                .status,
            204);
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_client().send(create_request(kUser)).status, 201);
  EXPECT_GE(SteadyClock::now() - start, 100ms);
}

TEST_F(RoomScenario, AddsEndpointDelayWhenAllocationFails) {
  ASSERT_EQ(put_create_latency(300), 200);
  ASSERT_EQ(put_allocator({{"latency_ms", {{"min", 200}, {"max", 200}}},
                           {"fail_next", 1}}),
            200);
  const TimedOutcome failed = send_timed(load_, create_request(kUser));
  EXPECT_EQ(failed.outcome, "503 room_server_unavailable");
  EXPECT_GE(failed.elapsed, 500ms);
}

// 同じユーザーの 2 件が、どちらも割り当てを待っている間は、まだルームにいない。
// 先に確定した 1 件だけが 201 になり、残りは割り当てのあとの 409 になる
TEST_F(RoomScenario, AddsEndpointDelayWhenUserJoinsDuringAllocation) {
  ASSERT_EQ(put_create_latency(500), 200);
  // 混んだ環境でも、2 件が割り当ての待ちで重なる長さにする
  ASSERT_EQ(put_allocator({{"latency_ms", {{"min", 2000}, {"max", 2000}}}}),
            200);
  std::vector<TimedOutcome> results(2);
  std::latch ready(static_cast<std::ptrdiff_t>(results.size()));
  {
    std::vector<std::jthread> threads;
    threads.reserve(results.size());
    for (TimedOutcome& result : results) {
      threads.emplace_back([&result, &ready] {
        ready.arrive_and_wait();
        try {
          HttpClient client = load_client();
          result = send_timed(client, create_request(kUser));
        } catch (const std::exception& error) {
          result.outcome = error.what();
        }
      });
    }
  }
  Counts counts;
  for (const TimedOutcome& result : results) {
    SCOPED_TRACE(result.outcome);
    ++counts[result.outcome];
    EXPECT_GE(result.elapsed, 2500ms);
  }
  EXPECT_EQ(counts, Counts({{"201", 1}, {"409 already_in_room", 1}}));
  // 409 になった作成のルームは残らない
  EXPECT_EQ(rooms_of(kUser), 1);
}

TEST_F(RoomScenario, DoesNotWaitBeforeAllocationOrForDatabaseFault) {
  ASSERT_FALSE(create(kUser, 4).empty());
  ASSERT_EQ(put_create_latency(3000), 200);
  const TimedOutcome in_room = send_timed(load_, create_request(kUser));
  EXPECT_EQ(in_room.outcome, "409 already_in_room");
  EXPECT_LT(in_room.elapsed, 2000ms);

  ASSERT_EQ(
      put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
          .status,
      200);
  const TimedOutcome failed = send_timed(load_, create_request(kSecondUser));
  EXPECT_EQ(failed.outcome, "500 internal_error");
  EXPECT_LT(failed.elapsed, 2000ms);
}

// 時間ではなく順番で確かめる。ワーカーの数より多くの作成が割り当てを待って
// いる間に、DB を使うほかの処理が終わるか
TEST_F(RoomScenario, WaitsForAllocationWithoutHoldingWorkers) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  ASSERT_EQ(put_allocator({{"latency_ms", {{"min", 5000}, {"max", 5000}}}}),
            200);
  const std::int64_t accepted_before =
      MetricsSnapshot(admin_).value(kAcceptedConnections);
  std::vector<std::string> outcomes(
      static_cast<std::size_t>(kPendingCreations));
  std::atomic<int> completed = 0;
  std::vector<std::jthread> threads;
  threads.reserve(outcomes.size());
  for (std::size_t i = 0; i < outcomes.size(); ++i) {
    threads.emplace_back([&outcomes, &completed, i] {
      const std::int64_t user =
          kConcurrentUsers.first + static_cast<std::int64_t>(i);
      try {
        outcomes.at(i) = outcome_of(load_client().send(create_request(user)));
      } catch (const std::exception& error) {
        outcomes.at(i) = error.what();
      }
      ++completed;
    });
  }
  // すべての接続が受け付けられ、割り当ての待ちに入るまで待つ
  EXPECT_TRUE(wait_until([this, accepted_before] {
    return MetricsSnapshot(admin_).value(kAcceptedConnections) -
               accepted_before >=
           kPendingCreations;
  }));

  // ワーカーと接続が空いていれば、待ちが終わる前に DB を使う処理も進む
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_.send(state_request(kSecondUser, id)).status, 200);
  EXPECT_LT(SteadyClock::now() - start, 2500ms);
  EXPECT_EQ(completed, 0);

  threads.clear();
  EXPECT_EQ(count(outcomes),
            Counts({{"201", static_cast<int>(kPendingCreations)}}));
}

TEST_F(RoomScenario, WaitsByDefaultWhenJoining) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_.send(join_request(kSecondUser, id)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 5ms);
}

TEST_F(RoomScenario, LimitsJoinDelay) {
  EXPECT_EQ(put_join_latency(0, 201), 400);
  EXPECT_EQ(put_join_latency(0, 200), 200);
}

TEST_F(RoomScenario, WaitsInLockEvenWhenFull) {
  const std::string id = create(kUser, 2);
  ASSERT_FALSE(id.empty());
  ASSERT_EQ(put_join_latency(100, 100), 200);
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  const auto start = SteadyClock::now();
  EXPECT_EQ(count(send_concurrently({join_request(kSecondUser, id),
                                     join_request(kThirdUser, id),
                                     join_request(kRoomUsers.first + 3, id)})),
            Counts({{"200", 1}, {"409 room_full", 2}}));
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(RoomScenario, KeepsCapacityWhenFiftyJoinConcurrently) {
  ASSERT_EQ(put_join_latency(1, 2), 200);
  const std::string id = create(kUser, 8);
  ASSERT_FALSE(id.empty());
  std::vector<std::int64_t> users(50);
  std::iota(users.begin(), users.end(), kConcurrentUsers.first);
  std::vector<HttpRequest> requests;
  requests.reserve(users.size());
  for (const std::int64_t user : users) {
    requests.push_back(join_request(user, id));
  }
  EXPECT_EQ(count(send_concurrently(requests)),
            Counts({{"200", 7}, {"409 room_full", 43}}));
  EXPECT_EQ(member_count(id), 8);
  EXPECT_EQ(member_rows(id), 8);
  EXPECT_EQ(load_.send(state_request(kUser, id)).json()["members"].size(), 8U);
}

TEST_F(RoomScenario, FailsDatabaseOnlyAfterValidRequests) {
  ASSERT_EQ(
      put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
          .status,
      200);
  EXPECT_EQ(load_.send(create_request(kUser, R"({"capacity":1})")).status, 400);
  EXPECT_EQ(load_.send(join_request(kUser, "0")).status, 400);
  EXPECT_EQ(load_.send(state_request(kUser, "x")).status, 400);
  EXPECT_TRUE(
      is_error(load_.send(create_request(kUser)), 500, "internal_error"));
  EXPECT_EQ(rooms_of(kUser), 0);
  EXPECT_EQ(load_.send(create_request(kUser)).status, 201);
}

TEST_F(RoomScenario, ResetRemovesRoomsAndMembers) {
  const std::string id = create(kUser, 4);
  ASSERT_FALSE(id.empty());
  ASSERT_EQ(load_.send(join_request(kSecondUser, id)).status, 200);

  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["rooms"]})"})
                .status,
            204);
  EXPECT_EQ(database_.integer("SELECT count(*) FROM rooms"), 0);
  EXPECT_EQ(database_.integer("SELECT count(*) FROM room_members"), 0);
  EXPECT_TRUE(
      is_error(load_.send(state_request(kUser, id)), 404, "room_not_found"));
  EXPECT_EQ(load_.send(create_request(kUser)).status, 201);
}

}  // namespace
}  // namespace ghost::scenario
