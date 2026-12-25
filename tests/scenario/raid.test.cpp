#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <latch>
#include <nlohmann/json.hpp>
#include <numeric>
#include <string>
#include <thread>
#include <utility>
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

const std::string kAttackEndpoint = "POST /v1/raids/{raid_id}/attacks";

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr auto kGuard = 20s;

constexpr std::int64_t kUser = kRaidUsers.first;

// 初期状態の最大 HP (db/master/raids.csv)
constexpr std::int64_t kInitialMaxHp = 10'000'000;

HttpRequest authorized(std::string method, std::string path,
                       std::int64_t user_id, std::string body = {}) {
  return {
      .method = std::move(method),
      .path = std::move(path),
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}},
      .body = std::move(body)};
}

HttpRequest attack_request(std::int64_t user_id, std::int64_t damage,
                           const std::string& raid_id = "1") {
  return authorized("POST", "/v1/raids/" + raid_id + "/attacks", user_id,
                    nlohmann::json({{"damage", damage}}).dump());
}

// 1 件の攻撃の結果。
struct Outcome {
  int status = 0;
  std::string body;
  std::string failure;

  [[nodiscard]] nlohmann::json json() const {
    return nlohmann::json::parse(body);
  }
};

// users のそれぞれが、別の接続で、レイド 1 に同時に damage のダメージを与える。
class ConcurrentAttacks {
 public:
  ConcurrentAttacks(const std::vector<std::int64_t>& users, std::int64_t damage)
      : outcomes_(users.size()),
        ready_(static_cast<std::ptrdiff_t>(users.size())) {
    threads_.reserve(users.size());
    try {
      for (std::size_t i = 0; i < users.size(); ++i) {
        threads_.emplace_back([this, i, damage, user_id = users[i]] {
          ready_.arrive_and_wait();
          try {
            const HttpResponse response =
                load_client().send(attack_request(user_id, damage));
            outcomes_[i].status = response.status;
            outcomes_[i].body = response.body;
          } catch (const std::exception& error) {
            outcomes_[i].failure = error.what();
          }
          ++completed_;
        });
      }
    } catch (...) {
      ready_.count_down(
          static_cast<std::ptrdiff_t>(users.size() - threads_.size()));
      throw;
    }
  }

  [[nodiscard]] std::size_t completed() const { return completed_; }
  [[nodiscard]] bool done() const { return completed_ == outcomes_.size(); }

  // すべての応答を待ち、送った順の結果を返す。
  const std::vector<Outcome>& wait() {
    threads_.clear();
    return outcomes_;
  }

 private:
  std::vector<Outcome> outcomes_;
  std::latch ready_;
  std::atomic<std::size_t> completed_ = 0;
  // スレッドがほかのメンバーを使うので、先に壊れるように最後に置く
  std::vector<std::jthread> threads_;
};

// 同時に送るテスト用の人を、先頭から count 人。
std::vector<std::int64_t> concurrent_users(std::int64_t count) {
  std::vector<std::int64_t> users(static_cast<std::size_t>(count));
  std::iota(users.begin(), users.end(), kConcurrentUsers.first);
  return users;
}

bool wait_until(const std::function<bool()>& done) {
  const auto deadline = SteadyClock::now() + kGuard;
  while (!done()) {
    if (SteadyClock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

class RaidScenario : public ScenarioTest {
 protected:
  int put_latency(int min_ms, int max_ms) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", kAttackEndpoint},
                               {"min_ms", min_ms},
                               {"max_ms", max_ms}})
                   .dump())
        .status;
  }

  int put_clock(const std::string& now) {
    return put(admin_, "/admin/clock",
               nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump())
        .status;
  }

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

  HttpClient admin_ = admin_client();
  Database database_;
};

TEST_F(RaidScenario, ReturnsStateAfterReset) {
  HttpClient client = load_client();
  const HttpResponse response =
      client.send(authorized("GET", "/v1/raids/1", kUser));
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
  HttpRequest without_token = authorized("GET", "/v1/raids/1", kUser);
  without_token.headers.clear();
  const HttpResponse unauthorized = client.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(is_error(client.send(authorized("GET", "/v1/raids/0", kUser)),
                       400, "invalid_parameter"));
  EXPECT_TRUE(is_error(client.send(authorized("GET", "/v1/raids/99999", kUser)),
                       404, "raid_not_found"));
}

TEST_F(RaidScenario, AttacksAndRecordsDamage) {
  ASSERT_EQ(put_hp(1000, 1000).status, 200);
  ASSERT_EQ(put_hp(2000, 2000, "2").status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.678Z"), 200);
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
  EXPECT_EQ(client.send(authorized("GET", "/v1/raids/1", kUser))
                .json()
                .at("current_hp"),
            700);
}

TEST_F(RaidScenario, TruncatesLastAttackAndRejectsAfterDefeat) {
  ASSERT_EQ(put_hp(1000, 150).status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.678Z"), 200);
  HttpClient client = load_client();
  const HttpResponse last = client.send(attack_request(kUser, 100'000));
  ASSERT_EQ(last.status, 200) << last.body;
  EXPECT_EQ(last.json(), nlohmann::json({{"raid_id", 1},
                                         {"damage_dealt", 150},
                                         {"current_hp", 0},
                                         {"defeated", true}}));
  const nlohmann::json state =
      client.send(authorized("GET", "/v1/raids/1", kUser)).json();
  EXPECT_EQ(state.at("status"), "defeated");
  EXPECT_EQ(state.at("defeated_by_user_id"), kUser);
  EXPECT_EQ(state.at("defeated_at"), "2030-01-02T03:04:05.678Z");

  EXPECT_TRUE(
      is_error(client.send(attack_request(kUser, 1)), 409, "raid_defeated"));
  EXPECT_EQ(total_damage(), 150);
}

TEST_F(RaidScenario, RejectsInvalidAttack) {
  HttpClient client = load_client();
  HttpRequest without_token = attack_request(kUser, 1);
  without_token.headers.clear();
  EXPECT_TRUE(is_error(client.send(without_token), 401, "unauthorized"));
  EXPECT_TRUE(is_error(client.send(attack_request(kUser, 1, "0")), 400,
                       "invalid_parameter"));
  for (const std::string body :
       {"", "{}", R"({"damage":0})", R"({"damage":100001})",
        R"({"damage":1.5})", R"({"damage":"1"})"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(is_error(
        client.send(authorized("POST", "/v1/raids/1/attacks", kUser, body)),
        400, "invalid_parameter"));
  }
  EXPECT_TRUE(is_error(client.send(attack_request(kUser, 1, "99999")), 404,
                       "raid_not_found"));
  EXPECT_EQ(total_damage(), 0);
}

TEST_F(RaidScenario, RejectsInvalidAdminRequest) {
  EXPECT_EQ(put_hp(10, 11).status, 400);
  EXPECT_EQ(put_hp(0, 0).status, 400);
  EXPECT_EQ(put_hp(1'000'000'000'000'001, 0).status, 400);
  EXPECT_EQ(put(admin_, "/admin/raids/1", R"({"max_hp":10})").status, 400);
  EXPECT_EQ(put_hp(10, 1, "0").status, 400);
  EXPECT_TRUE(is_error(put_hp(10, 1, "99999"), 404, "raid_not_found"));
}

TEST_F(RaidScenario, SetsHpThroughAdmin) {
  ASSERT_EQ(put_hp(1000, 1000).status, 200);
  ASSERT_EQ(load_client().send(attack_request(kUser, 1000)).status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.678Z"), 200);
  const HttpResponse zero = put_hp(2000, 0);
  ASSERT_EQ(zero.status, 200) << zero.body;
  EXPECT_EQ(zero.json().at("status"), "defeated");
  EXPECT_EQ(zero.json().at("defeated_at"), "2030-01-02T03:04:05.678Z");
  EXPECT_TRUE(zero.json().at("defeated_by_user_id").is_null());
  EXPECT_EQ(total_damage(), 0);

  const HttpResponse active = put_hp(2000, 1500);
  ASSERT_EQ(active.status, 200) << active.body;
  EXPECT_EQ(active.json(), nlohmann::json({{"id", 1},
                                           {"name", "氷の巨竜"},
                                           {"max_hp", 2000},
                                           {"current_hp", 1500},
                                           {"status", "active"},
                                           {"defeated_at", nullptr},
                                           {"defeated_by_user_id", nullptr}}));
}

TEST_F(RaidScenario, ResetRestoresRaids) {
  ASSERT_EQ(put_hp(1000, 1000).status, 200);
  ASSERT_EQ(load_client().send(attack_request(kUser, 100)).status, 200);
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["raids"]})"})
                .status,
            204);
  EXPECT_EQ(current_hp(), kInitialMaxHp);
  EXPECT_EQ(database_.integer("SELECT max_hp FROM raids WHERE id = 1"),
            kInitialMaxHp);
  EXPECT_EQ(total_damage(), 0);
}

TEST_F(RaidScenario, WaitsByDefault) {
  // 始めの初期化のあとに、遅延は 0 になっている
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_client().send(attack_request(kUser, 1)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 5ms);
}

TEST_F(RaidScenario, LimitsDelay) {
  EXPECT_EQ(put_latency(0, 201), 400);
  EXPECT_EQ(put_latency(0, 200), 200);
}

TEST_F(RaidScenario, WaitsInLockWhenDefeated) {
  ASSERT_EQ(put_hp(10, 0).status, 200);
  ASSERT_EQ(put_latency(100, 100), 200);
  const auto start = SteadyClock::now();
  ConcurrentAttacks attacks(concurrent_users(3), 1);
  for (const Outcome& outcome : attacks.wait()) {
    EXPECT_EQ(outcome.status, 409) << outcome.failure;
  }
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(RaidScenario, SumsDamageToHpLostWhenAttackedConcurrently) {
  ASSERT_EQ(put_latency(1, 2), 200);
  constexpr std::int64_t kHp = 1'000'000;
  ASSERT_EQ(put_hp(kHp, kHp).status, 200);
  std::int64_t dealt = 0;
  ConcurrentAttacks attacks(concurrent_users(500), 100);
  for (const Outcome& outcome : attacks.wait()) {
    ASSERT_EQ(outcome.status, 200) << outcome.failure << outcome.body;
    dealt += outcome.json().at("damage_dealt").get<std::int64_t>();
  }
  EXPECT_EQ(dealt, 500 * 100);
  EXPECT_EQ(kHp - current_hp(), dealt);
  EXPECT_EQ(total_damage(), dealt);
}

TEST_F(RaidScenario, DefeatsExactlyOnceWhenHpRunsOut) {
  ASSERT_EQ(put_latency(1, 2), 200);
  // 500 人が 100 ずつ与えると、200 人目で 0 になり、残りの 300 人は断られる
  constexpr std::int64_t kHp = 20'000;
  ASSERT_EQ(put_hp(kHp, kHp).status, 200);
  ConcurrentAttacks attacks(concurrent_users(500), 100);
  const auto& outcomes = attacks.wait();
  int accepted = 0;
  int rejected = 0;
  int defeated = 0;
  std::int64_t dealt = 0;
  for (const Outcome& outcome : outcomes) {
    SCOPED_TRACE(outcome.failure + outcome.body);
    if (outcome.status == 200) {
      ++accepted;
      dealt += outcome.json().at("damage_dealt").get<std::int64_t>();
      if (outcome.json().at("defeated").get<bool>()) {
        ++defeated;
      }
    } else if (outcome.status == 409) {
      ++rejected;
      EXPECT_EQ(outcome.json().at("error").at("code"), "raid_defeated");
    }
  }
  EXPECT_EQ(accepted + rejected, 500);
  EXPECT_EQ(accepted, 200);
  EXPECT_EQ(defeated, 1);
  EXPECT_EQ(dealt, kHp);
  EXPECT_EQ(current_hp(), 0);
  EXPECT_EQ(total_damage(), kHp);
}

TEST_F(RaidScenario, KeepsDamageEqualWhenHpSetDuringAttacks) {
  ASSERT_EQ(put_latency(1, 2), 200);
  constexpr std::int64_t kHp = 1'000'000;
  ASSERT_EQ(put_hp(kHp, kHp).status, 200);
  ConcurrentAttacks attacks(concurrent_users(500), 100);
  int sets = 0;
  EXPECT_TRUE(wait_until([&] {
    if (total_damage() >= 1000 && sets < 5) {
      EXPECT_EQ(put_hp(kHp, kHp).status, 200);
      ++sets;
    }
    return attacks.done();
  }));
  static_cast<void>(attacks.wait());
  // 最後に設定したあとの攻撃だけが、記録に残る
  EXPECT_GE(sets, 1);
  EXPECT_EQ(kHp - current_hp(), total_damage());
}

}  // namespace
}  // namespace ghost::scenario
