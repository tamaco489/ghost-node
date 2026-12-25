#include <gtest/gtest.h>

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;

constexpr std::int64_t kUser = kFriendRequestUsers.first;
constexpr std::int64_t kTarget = kUser + 1;

// 生成したデータで、フレンドが上限の 50 人いるユーザー
constexpr std::int64_t kFullUser = 1;
constexpr std::int64_t kFriendLimit = 50;

HttpRequest request(std::int64_t user_id, std::int64_t target_user_id) {
  return {
      .method = "POST",
      .path = "/v1/friends/requests",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)},
                  {"Content-Type", "application/json"}},
      .body = nlohmann::json({{"target_user_id", target_user_id}}).dump()};
}

// 同時に送るテスト用の人の全員が、target_user_id に送る申請。
std::vector<HttpRequest> requests_to(std::int64_t target_user_id) {
  std::vector<HttpRequest> requests;
  for (auto id = kConcurrentUsers.first; id <= kConcurrentUsers.last; ++id) {
    requests.push_back(request(id, target_user_id));
  }
  return requests;
}

HttpResponse clear_friend_requests(HttpClient& admin) {
  return admin.send({.method = "POST",
                     .path = "/admin/reset",
                     .headers = {{"Content-Type", "application/json"}},
                     .body = R"({"targets":["friend_requests"]})"});
}

std::int64_t friends_of(Database& database, std::int64_t user_id) {
  return database.integer("SELECT count(*) FROM friendships WHERE user_id = " +
                          std::to_string(user_id));
}

std::int64_t requests_received_by(Database& database, std::int64_t user_id) {
  return database.integer(
      "SELECT count(*) FROM friend_requests WHERE target_user_id = " +
      std::to_string(user_id));
}

class FriendRequestScenario : public ScenarioTest {
 protected:
  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(FriendRequestScenario, RequestsOnceUntilReset) {
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-02T03:04:05.678Z"})")
                .status,
            200);
  const HttpResponse created = load_.send(request(kUser, kTarget));
  ASSERT_EQ(created.status, 201) << created.body;
  EXPECT_EQ(created.header("content-type"), "application/json");
  const auto id =
      database_.integer("SELECT id FROM friend_requests WHERE from_user_id = " +
                        std::to_string(kUser) +
                        " AND target_user_id = " + std::to_string(kTarget));
  EXPECT_EQ(created.json(),
            nlohmann::json({{"request_id", id},
                            {"target_user_id", kTarget},
                            {"status", "pending"},
                            {"created_at", "2030-01-02T03:04:05.678Z"}}));

  EXPECT_TRUE(
      is_error(load_.send(request(kUser, kTarget)), 409, "already_requested"));
  EXPECT_EQ(requests_received_by(database_, kTarget), 1);

  ASSERT_EQ(clear_friend_requests(admin_).status, 204);
  EXPECT_EQ(database_.integer("SELECT count(*) FROM friend_requests"), 0);
  EXPECT_EQ(load_.send(request(kUser, kTarget)).status, 201);
}

TEST_F(FriendRequestScenario, RejectsInvalidRequest) {
  HttpRequest without_token = request(kUser, 0);
  without_token.headers.clear();
  const HttpResponse unauthorized = load_.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  for (const std::int64_t target : {std::int64_t{0}, kUser}) {
    SCOPED_TRACE(target);
    EXPECT_TRUE(
        is_error(load_.send(request(kUser, target)), 400, "invalid_parameter"));
  }
  EXPECT_TRUE(is_error(load_.send(request(kUser, 9'223'372'036'854'775'807)),
                       404, "user_not_found"));
  EXPECT_EQ(database_.integer("SELECT count(*) FROM friend_requests"), 0);
}

TEST_F(FriendRequestScenario, RejectsFriend) {
  // 自分の範囲の人と、生成したデータでフレンドになっている人の組
  const std::string friendship = " FROM friendships WHERE user_id BETWEEN " +
                                 std::to_string(kFriendRequestUsers.first) +
                                 " AND " +
                                 std::to_string(kFriendRequestUsers.last) +
                                 " ORDER BY user_id, friend_user_id LIMIT 1";
  const auto user_id = database_.integer("SELECT user_id" + friendship);
  const auto friend_id =
      database_.integer("SELECT friend_user_id" + friendship);
  EXPECT_TRUE(is_error(load_.send(request(user_id, friend_id)), 409,
                       "already_friends"));
}

TEST_F(FriendRequestScenario, RejectsUserWithFullFriends) {
  ASSERT_EQ(friends_of(database_, kFullUser), kFriendLimit);
  const HttpResponse response = load_.send(request(kUser, kFullUser));
  EXPECT_TRUE(is_error(response, 422, "friend_limit_reached"));
  EXPECT_EQ(response.json()["error"]["message"],
            "user 1 has reached the friend limit");
}

TEST_F(FriendRequestScenario, NeverExceedsLimitWithConcurrentUsers) {
  constexpr int kSenders = 100;
  const auto friends = friends_of(database_, kTarget);
  ASSERT_LT(friends, kFriendLimit);
  const auto accepted = static_cast<int>(kFriendLimit - friends);
  auto requests = requests_to(kTarget);
  requests.resize(kSenders);
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_EQ(clear_friend_requests(admin_).status, 204);
    EXPECT_EQ(
        count_outcomes(send_together(requests)),
        OutcomeCounts({{"201", accepted},
                       {"422 friend_limit_reached", kSenders - accepted}}));
    EXPECT_EQ(friends_of(database_, kTarget) +
                  requests_received_by(database_, kTarget),
              kFriendLimit);
  }
}

TEST_F(FriendRequestScenario, AcceptsSimultaneousRequestsFromBothSides) {
  // 隣どうしの 10 組が、互いに申請する
  std::vector<HttpRequest> requests;
  for (auto id = kFriendRequestUsers.first; id < kFriendRequestUsers.last;
       id += 2) {
    requests.push_back(request(id, id + 1));
    requests.push_back(request(id + 1, id));
  }
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_EQ(clear_friend_requests(admin_).status, 204);
    EXPECT_EQ(count_outcomes(send_together(requests)),
              OutcomeCounts({{"201", 20}}));
    EXPECT_EQ(database_.integer("SELECT count(*) FROM friend_requests"), 20);
  }
}

TEST_F(FriendRequestScenario, KeepsLimitWhenResetDuringLoad) {
  constexpr int kSenders = 500;
  const auto friends = friends_of(database_, kTarget);
  auto requests = requests_to(kTarget);
  requests.resize(kSenders);
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_EQ(clear_friend_requests(admin_).status, 204);
    ConcurrentRequests pending(requests);
    // 申請が 10 件以上たまるたびに消す
    int resets = 0;
    while (!pending.done()) {
      if (requests_received_by(database_, kTarget) >= 10) {
        EXPECT_EQ(clear_friend_requests(admin_).status, 204);
        ++resets;
      }
      std::this_thread::sleep_for(1ms);
    }
    OutcomeCounts counts = count_outcomes(pending.wait());

    // 申請の最中に、1 回は消したか
    EXPECT_GE(resets, 1);
    const auto received = requests_received_by(database_, kTarget);
    EXPECT_LE(friends + received, kFriendLimit);
    EXPECT_GT(counts["201"], received);
    EXPECT_EQ(counts["201"] + counts["422 friend_limit_reached"], kSenders)
        << nlohmann::json(counts).dump();
  }
}

}  // namespace
}  // namespace ghost::scenario
