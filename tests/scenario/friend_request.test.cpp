#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <latch>
#include <map>
#include <nlohmann/json.hpp>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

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

// 結果 (201、または 422 friend_limit_reached の形) ごとの件数。
using Counts = std::map<std::string, std::int64_t>;

std::string outcome_of(const HttpResponse& response) {
  std::string status = std::to_string(response.status);
  if (response.status == 201) {
    return status;
  }
  return status + " " +
         response.json().at("error").at("code").get<std::string>();
}

// requests を、別の接続で同時に送り、すべての応答を待つ。
Counts send_together(const std::vector<HttpRequest>& requests) {
  std::vector<std::string> outcomes(requests.size());
  std::latch ready(static_cast<std::ptrdiff_t>(requests.size()));
  {
    std::vector<std::jthread> threads;
    threads.reserve(requests.size());
    try {
      for (std::size_t i = 0; i < requests.size(); ++i) {
        threads.emplace_back([&, i] {
          ready.arrive_and_wait();
          try {
            outcomes[i] = outcome_of(load_client().send(requests[i]));
          } catch (const std::exception& error) {
            outcomes[i] = error.what();
          }
        });
      }
    } catch (...) {
      // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
      ready.count_down(
          static_cast<std::ptrdiff_t>(requests.size() - threads.size()));
      throw;
    }
  }
  Counts counts;
  for (const std::string& outcome : outcomes) {
    ++counts[outcome];
  }
  return counts;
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
  int put_latency(int milliseconds) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", "POST /v1/friends/requests"},
                               {"min_ms", milliseconds},
                               {"max_ms", milliseconds}})
                   .dump())
        .status;
  }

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

TEST_F(FriendRequestScenario, WaitsForConflictAndLimitButNotForOthers) {
  const auto elapsed = [this](const HttpRequest& sent,
                              const std::string& outcome) {
    const auto start = SteadyClock::now();
    EXPECT_EQ(outcome_of(load_.send(sent)), outcome);
    return SteadyClock::now() - start;
  };
  ASSERT_EQ(put_latency(300), 200);
  EXPECT_GE(elapsed(request(kUser, kTarget), "201"), 300ms);
  EXPECT_GE(elapsed(request(kUser, kTarget), "409 already_requested"), 300ms);
  EXPECT_GE(elapsed(request(kUser, kFullUser), "422 friend_limit_reached"),
            300ms);

  // 待たないことを見る。混んだ環境で遅れても、待った場合と見分けられる幅にする
  ASSERT_EQ(put_latency(3000), 200);
  HttpRequest without_token = request(kUser, kTarget);
  without_token.headers.clear();
  EXPECT_LT(elapsed(without_token, "401 unauthorized"), 2000ms);
  EXPECT_LT(elapsed(request(kUser, kUser), "400 invalid_parameter"), 2000ms);
  EXPECT_LT(
      elapsed(request(kUser, 9'223'372'036'854'775'807), "404 user_not_found"),
      2000ms);
  ASSERT_EQ(
      put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
          .status,
      200);
  EXPECT_LT(elapsed(request(kUser, kTarget), "500 internal_error"), 2000ms);
}

TEST_F(FriendRequestScenario, NeverExceedsLimitWithConcurrentUsers) {
  constexpr std::size_t kSenders = 100;
  const auto friends = friends_of(database_, kTarget);
  ASSERT_LT(friends, kFriendLimit);
  const auto accepted = kFriendLimit - friends;
  auto requests = requests_to(kTarget);
  requests.resize(kSenders);
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    ASSERT_EQ(clear_friend_requests(admin_).status, 204);
    EXPECT_EQ(send_together(requests),
              Counts({{"201", accepted},
                      {"422 friend_limit_reached",
                       static_cast<std::int64_t>(kSenders) - accepted}}));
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
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    ASSERT_EQ(clear_friend_requests(admin_).status, 204);
    EXPECT_EQ(send_together(requests), Counts({{"201", 20}}));
    EXPECT_EQ(database_.integer("SELECT count(*) FROM friend_requests"), 20);
  }
}

TEST_F(FriendRequestScenario, KeepsLimitWhenResetDuringLoad) {
  constexpr std::size_t kSenders = 500;
  const auto friends = friends_of(database_, kTarget);
  // 申請が 10 件以上たまるたびに消す。結果は、止めたあとに読む
  std::vector<std::string> resets;
  std::jthread resetter([&resets](const std::stop_token& stop) {
    try {
      HttpClient admin = admin_client();
      Database database;
      while (!stop.stop_requested()) {
        if (requests_received_by(database, kTarget) >= 10) {
          resets.push_back(std::to_string(clear_friend_requests(admin).status));
        }
        std::this_thread::sleep_for(1ms);
      }
    } catch (const std::exception& error) {
      resets.emplace_back(error.what());
    }
  });
  auto requests = requests_to(kTarget);
  requests.resize(kSenders);
  Counts counts = send_together(requests);
  resetter.request_stop();
  resetter.join();

  // 申請の最中に、1 回は消したか
  EXPECT_GE(resets.size(), 1);
  for (const std::string& reset : resets) {
    EXPECT_EQ(reset, "204");
  }
  const auto received = requests_received_by(database_, kTarget);
  EXPECT_LE(friends + received, kFriendLimit);
  EXPECT_GT(counts["201"], received);
  EXPECT_EQ(counts["201"] + counts["422 friend_limit_reached"],
            static_cast<std::int64_t>(kSenders))
      << nlohmann::json(counts).dump();
}

}  // namespace
}  // namespace ghost::scenario
