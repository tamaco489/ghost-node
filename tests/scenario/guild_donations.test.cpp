#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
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
using SteadyClock = std::chrono::steady_clock;

const std::string kDonateEndpoint = "POST /v1/guilds/{guild_id}/donations";

constexpr std::int64_t kUser = kDonationUsers.first;
constexpr std::int64_t kOtherUser = kDonationUsers.first + 1;
// 寄付の前に、それぞれのユーザーが持つコイン
constexpr std::int64_t kInitialCoins = 100;

HttpRequest donate_request(std::int64_t user_id, const std::string& body,
                           const std::string& guild = "1") {
  return {
      .method = "POST",
      .path = "/v1/guilds/" + guild + "/donations",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)},
                  {"Content-Type", "application/json"}},
      .body = body};
}

HttpRequest join_request(std::int64_t user_id, const std::string& guild = "1") {
  return {
      .method = "POST",
      .path = "/v1/guilds/" + guild + "/join",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}}};
}

std::string coins_body(std::int64_t coins) {
  return nlohmann::json({{"coins", coins}}).dump();
}

class DonationScenario : public ScenarioTest {
 protected:
  // ギルドの状態は、定員を除いて、初期化で戻る
  void SetUp() override {
    ScenarioTest::SetUp();
    if (HasFatalFailure()) {
      return;
    }
    database_.execute(
        "UPDATE guilds SET capacity = 30 WHERE id BETWEEN 1 AND 5");
    prepare_donors();
  }

  // 範囲のユーザーのコインを揃え、ギルド 1 に加入させる。どのギルドにも
  // 加入していない状態で呼ぶ
  void prepare_donors() {
    database_.execute(
        "UPDATE wallets SET coins = " + std::to_string(kInitialCoins) +
        " WHERE user_id BETWEEN " + std::to_string(kDonationUsers.first) +
        " AND " + std::to_string(kDonationUsers.last));
    HttpClient client = load_client();
    for (std::int64_t user = kDonationUsers.first; user <= kDonationUsers.last;
         ++user) {
      ASSERT_EQ(client.send(join_request(user)).status, 200);
    }
  }

  int put_latency(int min_ms, int max_ms) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", kDonateEndpoint},
                               {"min_ms", min_ms},
                               {"max_ms", max_ms}})
                   .dump())
        .status;
  }

  std::int64_t shared_coins(int guild) {
    return database_.integer("SELECT shared_coins FROM guilds WHERE id = " +
                             std::to_string(guild));
  }

  std::int64_t coins(std::int64_t user_id) {
    return database_.integer("SELECT coins FROM wallets WHERE user_id = " +
                             std::to_string(user_id));
  }

  std::int64_t total_user_coins() {
    return database_.integer(
        "SELECT sum(coins) FROM wallets WHERE user_id BETWEEN " +
        std::to_string(kDonationUsers.first) + " AND " +
        std::to_string(kDonationUsers.last));
  }

  HttpClient admin_ = admin_client();
  Database database_;
};

TEST_F(DonationScenario, DonatesAndReturnsBalances) {
  HttpClient client = load_client();
  const std::int64_t before = shared_coins(1);
  const HttpResponse donated =
      client.send(donate_request(kUser, coins_body(30)));
  ASSERT_EQ(donated.status, 200) << donated.body;
  EXPECT_EQ(donated.header("content-type"), "application/json");
  EXPECT_EQ(donated.json(), nlohmann::json({{"guild_id", 1},
                                            {"donated_coins", 30},
                                            {"shared_coins", before + 30},
                                            {"coins", kInitialCoins - 30}}));
  EXPECT_EQ(shared_coins(1), before + 30);
  EXPECT_EQ(coins(kUser), kInitialCoins - 30);
  EXPECT_EQ(client
                .send({.method = "GET",
                       .path = "/v1/guilds/1",
                       .headers = {{"Authorization",
                                    "Bearer user-" + std::to_string(kUser)}}})
                .json()["shared_coins"],
            before + 30);
}

TEST_F(DonationScenario, RejectsInvalidRequest) {
  HttpClient client = load_client();
  HttpRequest without_token = donate_request(kUser, coins_body(1), "0");
  without_token.headers = {{"Content-Type", "application/json"}};
  const HttpResponse unauthorized = client.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");

  for (const std::string guild : {"0", "x"}) {
    SCOPED_TRACE(guild);
    EXPECT_TRUE(
        is_error(client.send(donate_request(kUser, coins_body(1), guild)), 400,
                 "invalid_parameter"));
  }
  for (const std::string body :
       {R"({"coins":0})", R"({"coins":1000001})", R"({"coins":1.5})",
        R"({"coins":"1"})", R"({})", "x", ""}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(is_error(client.send(donate_request(kUser, body)), 400,
                         "invalid_parameter"));
  }
  EXPECT_EQ(coins(kUser), kInitialCoins);
}

TEST_F(DonationScenario, IgnoresUnknownFields) {
  const std::int64_t before = shared_coins(1);
  const HttpResponse donated =
      load_client().send(donate_request(kUser, R"({"coins":30,"extra":1})"));
  ASSERT_EQ(donated.status, 200) << donated.body;
  EXPECT_EQ(donated.json(), nlohmann::json({{"guild_id", 1},
                                            {"donated_coins", 30},
                                            {"shared_coins", before + 30},
                                            {"coins", kInitialCoins - 30}}));
}

TEST_F(DonationScenario, RejectsMissingGuildNonMemberAndShortage) {
  HttpClient client = load_client();
  const std::int64_t before = shared_coins(1);
  const HttpResponse missing =
      client.send(donate_request(kUser, coins_body(1), "99999"));
  EXPECT_TRUE(is_error(missing, 404, "guild_not_found"));
  EXPECT_TRUE(is_error(client.send(donate_request(kUser, coins_body(1), "2")),
                       409, "not_a_member"));
  EXPECT_TRUE(is_error(
      client.send(donate_request(kUser, coins_body(kInitialCoins + 1))), 422,
      "insufficient_coins"));
  EXPECT_EQ(
      client.send(donate_request(kOtherUser, coins_body(kInitialCoins))).status,
      200);
  EXPECT_EQ(shared_coins(1), before + kInitialCoins);
  EXPECT_EQ(coins(kUser), kInitialCoins);
  EXPECT_EQ(coins(kOtherUser), 0);
}

TEST_F(DonationScenario, LimitsDelay) {
  EXPECT_EQ(put_latency(0, 201), 400);
  EXPECT_EQ(put_latency(0, 200), 200);
}

TEST_F(DonationScenario, WaitsByDefault) {
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_client().send(donate_request(kUser, coins_body(1))).status,
            200);
  EXPECT_GE(SteadyClock::now() - start, 5ms);
}

TEST_F(DonationScenario, WaitsInLockEvenWhenRejected) {
  ASSERT_EQ(put_latency(100, 100), 200);
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  const auto start = SteadyClock::now();
  std::vector<HttpRequest> requests;
  requests.reserve(3);
  for (std::int64_t i = 0; i < 3; ++i) {
    requests.push_back(donate_request(kDonationUsers.first + i,
                                      coins_body(kInitialCoins + 1)));
  }
  const auto results = send_together(requests);
  EXPECT_GE(SteadyClock::now() - start, 300ms);
  EXPECT_EQ(count_outcomes(results),
            OutcomeCounts({{"422 insufficient_coins", 3}}));
}

// 1 人が同時に 2 回寄付しても、持っている分を超えない。増分と減少が合うか
TEST_F(DonationScenario, KeepsTotalsEqualWhenDonatedConcurrently) {
  ASSERT_EQ(put_latency(1, 2), 200);
  constexpr std::int64_t kDonation = 60;
  constexpr int kUsers =
      static_cast<int>(kDonationUsers.last - kDonationUsers.first + 1);
  // 同じ人の 2 件が並ぶ順に送る
  std::vector<HttpRequest> requests;
  for (std::int64_t user = kDonationUsers.first; user <= kDonationUsers.last;
       ++user) {
    requests.insert(requests.end(), 2,
                    donate_request(user, coins_body(kDonation)));
  }
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"guilds"}));
    ASSERT_NO_FATAL_FAILURE(prepare_donors());
    const std::int64_t shared_before = shared_coins(1);
    const std::int64_t users_before = total_user_coins();
    EXPECT_EQ(
        count_outcomes(send_together(requests)),
        OutcomeCounts({{"200", kUsers}, {"422 insufficient_coins", kUsers}}));
    EXPECT_EQ(shared_coins(1) - shared_before, kUsers * kDonation);
    EXPECT_EQ(users_before - total_user_coins(), kUsers * kDonation);
  }
}

}  // namespace
}  // namespace ghost::scenario
