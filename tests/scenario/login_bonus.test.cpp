#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/request.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

constexpr std::int64_t kUser = kLoginBonusUsers.first;

HttpRequest receive_request() {
  return authorized_request(kUser, "POST", "/v1/login-bonus");
}

// db/master/login_bonus_rewards.csv の 1 日目と 2 日目
const nlohmann::json kFirstReward = {
    {"type", "coins"}, {"item_id", nullptr}, {"quantity", 500}};
const nlohmann::json kSecondReward = {
    {"type", "item"}, {"item_id", 4001}, {"quantity", 1}};

// 報酬を受け取ったときの本文。
nlohmann::json received_body(int consecutive_days,
                             const nlohmann::json& reward) {
  return {{"received", true},
          {"consecutive_days", consecutive_days},
          {"rewards", nlohmann::json::array({reward})}};
}

class LoginBonus : public ScenarioTest {
 protected:
  // 日本時間の 2030-01-01 が終わる 1 ミリ秒前で時刻を止める。
  // まだ受け取ったことがなく、プレゼントもない状態にする
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T23:59:59.999+09:00"));
    change_user(kUser, {{"access_token_expires_at", "2099-12-31T23:59:59Z"},
                        {"last_login_bonus_date", nullptr},
                        {"presents", nlohmann::json::array()}});
  }

  nlohmann::json receive() {
    const HttpResponse response = load_.send(receive_request());
    EXPECT_EQ(response.status, 200) << response.body;
    EXPECT_EQ(response.header("content-type"), "application/json");
    return response.json();
  }

  // 新しい順
  nlohmann::json presents() {
    const HttpResponse response =
        load_.send(authorized_request(kUser, "GET", "/v1/users/me/presents"));
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json().at("data");
  }

  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(LoginBonus, ReceivesOncePerDayInJapan) {
  EXPECT_EQ(receive(), received_body(1, kFirstReward));
  EXPECT_EQ(receive(), nlohmann::json({{"received", false},
                                       {"consecutive_days", 1},
                                       {"rewards", nlohmann::json::array()}}));

  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T00:00:00+09:00"));
  EXPECT_EQ(receive(), received_body(2, kSecondReward));
  EXPECT_EQ(receive()["received"], false);

  const nlohmann::json data = presents();
  ASSERT_EQ(data.size(), 2U);
  EXPECT_EQ(data.at(0).at("reward"), kSecondReward);
  EXPECT_EQ(data.at(0).at("message"), "ログインボーナス 2 日目");
  EXPECT_EQ(data.at(0).at("created_at"), "2030-01-01T15:00:00.000Z");
  EXPECT_EQ(data.at(0).at("expires_at"), "2030-01-31T15:00:00.000Z");
  EXPECT_EQ(data.at(1).at("message"), "ログインボーナス 1 日目");
}

TEST_F(LoginBonus, ContinuesFromStateChangedByAdmin) {
  ASSERT_NO_FATAL_FAILURE(
      change_user(kUser, {{"last_login_bonus_date", "2029-12-31"},
                          {"login_bonus_consecutive_days", 7}}));
  // 報酬は 1 日目に戻り、日数は戻らない
  EXPECT_EQ(receive(), received_body(8, kFirstReward));
  EXPECT_EQ(presents().at(0).at("message"), "ログインボーナス 8 日目");

  const HttpResponse state =
      put(admin_, "/admin/users/" + std::to_string(kUser), "{}");
  EXPECT_EQ(state.json()["last_login_bonus_date"], "2030-01-01");
  EXPECT_EQ(state.json()["login_bonus_consecutive_days"], 8);
  EXPECT_TRUE(is_error(put(admin_, "/admin/users/" + std::to_string(kUser),
                           R"({"login_bonus_consecutive_days":0})"),
                       400, "invalid_parameter"));
}

TEST_F(LoginBonus, RequiresValidToken) {
  const HttpResponse missing =
      load_.send({.method = "POST", .path = "/v1/login-bonus"});
  EXPECT_TRUE(is_error(missing, 401, "unauthorized"));
  EXPECT_EQ(missing.header("www-authenticate"), "Bearer");

  ASSERT_NO_FATAL_FAILURE(change_user(
      kUser, {{"access_token_expires_at", "2020-01-01T00:00:00Z"}}));
  EXPECT_TRUE(is_error(load_.send(receive_request()), 401, "token_expired"));
}

TEST_F(LoginBonus, AddsOnePresentWhenSentTogether) {
  constexpr int kSenders = 20;
  // 遅延を入れ、全員が、まだ受け取っていない状態を読んでから受け取る
  ASSERT_NO_FATAL_FAILURE(set_latency("POST /v1/login-bonus", 200ms));
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(
        change_user(kUser, {{"last_login_bonus_date", nullptr},
                            {"presents", nlohmann::json::array()}}));
    const auto results =
        send_together(std::vector(kSenders, receive_request()));
    ASSERT_EQ(count_outcomes(results), OutcomeCounts({{"200", kSenders}}));
    int received = 0;
    for (const SendResult& result : results) {
      const nlohmann::json body = result.response.json();
      EXPECT_EQ(body.at("consecutive_days"), 1);
      received += body.at("received").get<bool>() ? 1 : 0;
    }
    EXPECT_EQ(received, 1);
    EXPECT_EQ(presents().size(), 1U);
    EXPECT_EQ(
        database_.integer("SELECT count(*) FROM presents WHERE user_id = " +
                          std::to_string(kUser)),
        1);
    EXPECT_EQ(database_.integer("SELECT count(*) FROM login_bonuses WHERE "
                                "last_date = '2030-01-01' AND "
                                "consecutive_days = 1 AND user_id = " +
                                std::to_string(kUser)),
              1);
  }
}

TEST_F(LoginBonus, WaitsOnlyForFirstReceiptOfDay) {
  ASSERT_NO_FATAL_FAILURE(set_latency("POST /v1/login-bonus", 1000ms));
  const auto elapsed = [this](bool received) {
    const auto start = SteadyClock::now();
    EXPECT_EQ(receive().at("received"), received);
    return SteadyClock::now() - start;
  };
  const auto first = elapsed(true);
  EXPECT_GE(first, 1000ms);
  EXPECT_LT(first, 3000ms);
  EXPECT_LT(elapsed(false), 1000ms);
}

// 待つかどうかは、受け取りとは別に、遅延の前に決める。
TEST_F(LoginBonus, WaitsFromStartOfDayInJapan) {
  ASSERT_NO_FATAL_FAILURE(
      change_user(kUser, {{"last_login_bonus_date", "2030-01-01"},
                          {"login_bonus_consecutive_days", 1}}));
  ASSERT_NO_FATAL_FAILURE(set_latency("POST /v1/login-bonus", 2000ms));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T23:59:59+09:00"));
  auto start = SteadyClock::now();
  EXPECT_EQ(receive().at("received"), false);
  EXPECT_LT(SteadyClock::now() - start, 2000ms);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T00:00:00+09:00"));
  start = SteadyClock::now();
  EXPECT_EQ(receive().at("received"), true);
  EXPECT_GE(SteadyClock::now() - start, 2000ms);
}

TEST_F(LoginBonus, UsesDefaultDelayForFirstReceipt) {
  ASSERT_NO_FATAL_FAILURE(reset_state({"latency"}));
  const auto start = SteadyClock::now();
  EXPECT_EQ(receive().at("received"), true);
  EXPECT_GE(SteadyClock::now() - start, 80ms);
}

TEST_F(LoginBonus, DatabaseFaultChangesNothing) {
  ASSERT_NO_FATAL_FAILURE(fail_next_database());
  EXPECT_TRUE(is_error(load_.send(receive_request()), 500, "internal_error"));
  EXPECT_TRUE(presents().empty());
  EXPECT_EQ(receive().at("received"), true);
}

}  // namespace
}  // namespace ghost::scenario
