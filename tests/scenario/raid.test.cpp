#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/request.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"
#include "support/wait_until.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

const std::string kAttackEndpoint = "POST /v1/raids/{raid_id}/attacks";

constexpr std::int64_t kUser = kRaidUsers.first;

// 初期状態の最大 HP (db/master/raids.csv)
constexpr std::int64_t kInitialMaxHp = 10'000'000;

HttpRequest attack_request(std::int64_t user_id, std::int64_t damage,
                           const std::string& raid_id = "1") {
  return authorized_request(user_id, "POST",
                            "/v1/raids/" + raid_id + "/attacks",
                            nlohmann::json({{"damage", damage}}).dump());
}

// 同時に送るテスト用の人を、先頭から count 人。
std::vector<std::int64_t> concurrent_users(std::int64_t count) {
  std::vector<std::int64_t> users(static_cast<std::size_t>(count));
  std::iota(users.begin(), users.end(), kConcurrentUsers.first);
  return users;
}

// users のそれぞれが、レイド 1 に damage のダメージを与えるリクエスト。
std::vector<HttpRequest> attack_requests(const std::vector<std::int64_t>& users,
                                         std::int64_t damage) {
  std::vector<HttpRequest> requests;
  requests.reserve(users.size());
  for (const std::int64_t user_id : users) {
    requests.push_back(attack_request(user_id, damage));
  }
  return requests;
}

// 成功した攻撃の応答にある、与えたダメージの合計。
std::int64_t damage_dealt(const std::vector<SendResult>& results) {
  std::int64_t total = 0;
  for (const SendResult& result : results) {
    if (result.response.status == 200) {
      total += result.response.json().at("damage_dealt").get<std::int64_t>();
    }
  }
  return total;
}

class RaidScenario : public ScenarioTest {
 protected:
  HttpResponse put_hp(std::int64_t max_hp, std::int64_t current_hp,
                      const std::string& raid_id = "1") {
    return put(admin_, "/admin/raids/" + raid_id,
               nlohmann::json({{"max_hp", max_hp}, {"current_hp", current_hp}})
                   .dump());
  }

  std::int64_t current_hp() {
    return database_.integer("SELECT current_hp FROM raids WHERE id = 1");
  }

  std::int64_t total_damage() {
    return database_.integer(
        "SELECT COALESCE(sum(damage_dealt), 0) FROM raid_attacks "
        "WHERE raid_id = 1");
  }

  Database database_;
};

TEST_F(RaidScenario, ReturnsStateAfterReset) {
  HttpClient client = load_client();
  const HttpResponse response =
      client.send(authorized_request(kUser, "GET", "/v1/raids/1"));
  ASSERT_EQ(response.status, 200) << response.body;
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_EQ(response.json(),
            nlohmann::json({{"id", 1},
                            {"name", "氷の巨竜"},
                            {"max_hp", kInitialMaxHp},
                            {"current_hp", kInitialMaxHp},
                            {"status", "active"},
                            {"defeated_at", nullptr},
                            {"defeated_by_user_id", nullptr}}));
}

TEST_F(RaidScenario, RejectsInvalidStateRequest) {
  HttpClient client = load_client();
  const HttpRequest anonymous =
      without_token(authorized_request(kUser, "GET", "/v1/raids/1"));
  const HttpResponse unauthorized = client.send(anonymous);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(
      is_error(client.send(authorized_request(kUser, "GET", "/v1/raids/0")),
               400, "invalid_parameter"));
  EXPECT_TRUE(
      is_error(client.send(authorized_request(kUser, "GET", "/v1/raids/99999")),
               404, "raid_not_found"));
}

TEST_F(RaidScenario, AttacksAndRecordsDamage) {
  ASSERT_EQ(put_hp(1000, 1000).status, 200);
  ASSERT_EQ(put_hp(2000, 2000, "2").status, 200);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  HttpClient client = load_client();
  const HttpResponse attacked = client.send(attack_request(kUser, 300));
  ASSERT_EQ(attacked.status, 200) << attacked.body;
  EXPECT_EQ(attacked.json(), nlohmann::json({{"raid_id", 1},
                                             {"damage_dealt", 300},
                                             {"current_hp", 700},
                                             {"defeated", false}}));
  EXPECT_EQ(database_.integer("SELECT count(*) FROM raid_attacks WHERE "
                              "raid_id = 1 AND damage_dealt = 300 AND "
                              "attacked_at = '2030-01-02T03:04:05.678Z' AND "
                              "user_id = " +
                              std::to_string(kUser)),
            1);
  EXPECT_EQ(database_.integer("SELECT current_hp FROM raids WHERE id = 2"),
            2000);
  EXPECT_EQ(client.send(authorized_request(kUser, "GET", "/v1/raids/1"))
                .json()
                .at("current_hp"),
            700);
}

TEST_F(RaidScenario, TruncatesLastAttackAndRejectsAfterDefeat) {
  ASSERT_EQ(put_hp(1000, 150).status, 200);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  HttpClient client = load_client();
  const HttpResponse last = client.send(attack_request(kUser, 100'000));
  ASSERT_EQ(last.status, 200) << last.body;
  EXPECT_EQ(last.json(), nlohmann::json({{"raid_id", 1},
                                         {"damage_dealt", 150},
                                         {"current_hp", 0},
                                         {"defeated", true}}));
  const nlohmann::json state =
      client.send(authorized_request(kUser, "GET", "/v1/raids/1")).json();
  EXPECT_EQ(state.at("status"), "defeated");
  EXPECT_EQ(state.at("defeated_by_user_id"), kUser);
  EXPECT_EQ(state.at("defeated_at"), "2030-01-02T03:04:05.678Z");

  EXPECT_TRUE(
      is_error(client.send(attack_request(kUser, 1)), 409, "raid_defeated"));
  EXPECT_EQ(total_damage(), 150);
}

TEST_F(RaidScenario, RejectsInvalidAttack) {
  HttpClient client = load_client();
  const HttpRequest anonymous = without_token(attack_request(kUser, 1));
  EXPECT_TRUE(is_error(client.send(anonymous), 401, "unauthorized"));
  EXPECT_TRUE(is_error(client.send(attack_request(kUser, 1, "0")), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(is_error(
      client.send(authorized_request(kUser, "POST", "/v1/raids/1/attacks",
                                     R"({"damage":100001})")),
      400, "invalid_parameter"));
  EXPECT_TRUE(is_error(client.send(attack_request(kUser, 1, "99999")), 404,
                       "raid_not_found"));
  EXPECT_EQ(total_damage(), 0);
}

TEST_F(RaidScenario, ResetRestoresRaids) {
  ASSERT_EQ(put_hp(1000, 1000).status, 200);
  ASSERT_EQ(load_client().send(attack_request(kUser, 100)).status, 200);
  ASSERT_NO_FATAL_FAILURE(reset_state({"raids"}));
  EXPECT_EQ(current_hp(), kInitialMaxHp);
  EXPECT_EQ(database_.integer("SELECT max_hp FROM raids WHERE id = 1"),
            kInitialMaxHp);
  EXPECT_EQ(total_damage(), 0);
}

TEST_F(RaidScenario, WaitsByDefault) {
  // 始めの初期化のあとに、遅延は 0 になっている
  ASSERT_NO_FATAL_FAILURE(reset_state({"latency"}));
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_client().send(attack_request(kUser, 1)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 5ms);
}

TEST_F(RaidScenario, WaitsInLockWhenDefeated) {
  ASSERT_EQ(put_hp(10, 0).status, 200);
  ASSERT_NO_FATAL_FAILURE(set_latency(kAttackEndpoint, 100ms, 100ms));
  const auto start = SteadyClock::now();
  EXPECT_EQ(
      count_outcomes(send_together(attack_requests(concurrent_users(3), 1))),
      OutcomeCounts({{"409 raid_defeated", 3}}));
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(RaidScenario, SumsDamageToHpLostWhenAttackedConcurrently) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kAttackEndpoint, 1ms, 2ms));
  constexpr std::int64_t kHp = 1'000'000;
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"raids"}));
    ASSERT_EQ(put_hp(kHp, kHp).status, 200);
    const auto results =
        send_together(attack_requests(concurrent_users(500), 100));
    ASSERT_EQ(count_outcomes(results), OutcomeCounts({{"200", 500}}));
    const std::int64_t dealt = damage_dealt(results);
    EXPECT_EQ(dealt, 500 * 100);
    EXPECT_EQ(kHp - current_hp(), dealt);
    EXPECT_EQ(total_damage(), dealt);
  }
}

TEST_F(RaidScenario, DefeatsExactlyOnceWhenHpRunsOut) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kAttackEndpoint, 1ms, 2ms));
  // 500 人が 100 ずつ与えると、200 人目で 0 になり、残りの 300 人は断られる
  constexpr std::int64_t kHp = 20'000;
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"raids"}));
    ASSERT_EQ(put_hp(kHp, kHp).status, 200);
    const auto results =
        send_together(attack_requests(concurrent_users(500), 100));
    EXPECT_EQ(count_outcomes(results),
              OutcomeCounts({{"200", 200}, {"409 raid_defeated", 300}}));
    int defeated = 0;
    for (const SendResult& result : results) {
      if (result.response.status == 200 &&
          result.response.json().at("defeated").get<bool>()) {
        ++defeated;
      }
    }
    EXPECT_EQ(defeated, 1);
    EXPECT_EQ(damage_dealt(results), kHp);
    EXPECT_EQ(current_hp(), 0);
    EXPECT_EQ(total_damage(), kHp);
  }
}

TEST_F(RaidScenario, KeepsDamageEqualWhenHpSetDuringAttacks) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kAttackEndpoint, 1ms, 2ms));
  constexpr std::int64_t kHp = 1'000'000;
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"raids"}));
    ASSERT_EQ(put_hp(kHp, kHp).status, 200);
    ConcurrentRequests attacks(attack_requests(concurrent_users(500), 100));
    int sets = 0;
    EXPECT_TRUE(wait_until([&] {
      if (total_damage() >= 1000 && sets < 5) {
        EXPECT_EQ(put_hp(kHp, kHp).status, 200);
        ++sets;
      }
      return attacks.done();
    }));
    const auto& results = attacks.wait();
    ASSERT_EQ(count_outcomes(results), OutcomeCounts({{"200", 500}}));
    EXPECT_EQ(damage_dealt(results), 500 * 100);
    // 最後に設定したあとの攻撃だけが、記録に残る
    EXPECT_GE(sets, 1);
    EXPECT_LT(total_damage(), 500 * 100);
    EXPECT_EQ(kHp - current_hp(), total_damage());
  }
}

}  // namespace
}  // namespace ghost::scenario
