#include "ghost/raid/raid.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"

namespace ghost::raid {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kNow =
    std::chrono::sys_days{2026y / 1 / 1} + 1ms;
constexpr sim::Clock::TimePoint kLater = kNow + 1h;

class AdjustedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return time; }

  TimePoint time = kNow;
};

std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-db で動かす");
  }
  return value;
}

std::unique_ptr<db::Connection> connect() {
  return db::connect({.host = environment("GHOST_TEST_DB_HOST"),
                      .user = environment("GHOST_TEST_DB_USER"),
                      .password = environment("GHOST_TEST_DB_PASSWORD"),
                      .database = environment("GHOST_TEST_SCHEMA_DB_NAME")});
}

// pid の接続が、ロックを待ち始めたかを返す。
bool wait_until_blocked(std::int32_t pid) {
  const auto observer = connect();
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto transaction = observer->begin();
    const db::Result result =
        transaction->execute("SELECT cardinality(pg_blocking_pids($1))", {pid});
    if (result.rows.at(0).at(0).get<std::int32_t>() > 0) {
      return true;
    }
    std::this_thread::sleep_for(10ms);
  }
  return false;
}

class RaidDatabaseTest : public ::testing::Test {
 protected:
  // 初期値は、1 が最大 HP 1000、2 が最大 HP 5000。
  void SetUp() override {
    run("TRUNCATE raids, raid_attacks", {});
    run("INSERT INTO raids (id, name, initial_max_hp, max_hp, current_hp, "
        "status) VALUES (1, 'a', 1000, 1000, 1000, 'active'), "
        "(2, 'b', 5000, 5000, 5000, 'active')",
        {});
  }

  // 1 つの SQL だけのトランザクションを確定し、結果を返す。
  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  std::variant<AttackResult, http::Error> attack_raid(std::int64_t id,
                                                      std::int64_t user_id,
                                                      std::int64_t damage) {
    const auto transaction = connection_->begin();
    auto result = attack(*transaction, id, user_id, damage, clock_, [] {});
    transaction->commit();
    return result;
  }

  // 1 行目の bigint の列を読む。bigint の sum() は numeric になるので、
  // bigint に変えてから渡す
  std::int64_t integer(const std::string& sql) {
    return run(sql, {}).rows.at(0).at(0).get<std::int64_t>();
  }

  AdjustedClock clock_;
  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(RaidDatabaseTest, RecordsActualDamage) {
  const auto result = attack_raid(1, 7, 300);
  EXPECT_EQ(std::get<AttackResult>(result).current_hp, 700);
  const db::Result saved = run(
      "SELECT raid_id, user_id, damage_dealt, attacked_at FROM raid_attacks",
      {});
  ASSERT_EQ(saved.rows.size(), 1);
  EXPECT_EQ(saved.rows.at(0).at(0).get<std::int64_t>(), 1);
  EXPECT_EQ(saved.rows.at(0).at(1).get<std::int64_t>(), 7);
  EXPECT_EQ(saved.rows.at(0).at(2).get<std::int64_t>(), 300);
  EXPECT_TRUE(saved.rows.at(0).at(3).get<db::Timestamp>() == kNow);
  EXPECT_EQ(integer("SELECT current_hp FROM raids WHERE id = 1"), 700);
  EXPECT_EQ(integer("SELECT current_hp FROM raids WHERE id = 2"), 5000);
}

TEST_F(RaidDatabaseTest, DefeatsOnceAndRejectsFurtherAttacks) {
  ASSERT_EQ(std::get<AttackResult>(attack_raid(1, 7, 900)).current_hp, 100);
  clock_.time = kLater;
  const auto last = std::get<AttackResult>(attack_raid(1, 8, 100'000));
  EXPECT_EQ(last.damage_dealt, 100);
  EXPECT_TRUE(last.defeated);

  const db::Result raid = run(
      "SELECT status, current_hp, defeated_at, defeated_by_user_id FROM raids "
      "WHERE id = 1",
      {});
  EXPECT_EQ(raid.rows.at(0).at(0).get<std::string>(), "defeated");
  EXPECT_EQ(raid.rows.at(0).at(1).get<std::int64_t>(), 0);
  EXPECT_TRUE(raid.rows.at(0).at(2).get<db::Timestamp>() == kLater);
  EXPECT_EQ(raid.rows.at(0).at(3).get<std::int64_t>(), 8);

  const auto rejected = attack_raid(1, 9, 1);
  EXPECT_EQ(std::get<http::Error>(rejected).code, "raid_defeated");
  EXPECT_EQ(integer("SELECT count(*) FROM raid_attacks"), 2);
  EXPECT_EQ(integer("SELECT sum(damage_dealt)::bigint FROM raid_attacks"),
            1000);
  EXPECT_EQ(std::get<http::Error>(attack_raid(3, 9, 1)).code, "raid_not_found");
}

TEST_F(RaidDatabaseTest, ChangesHpAndClearsRecords) {
  ASSERT_EQ(std::get<AttackResult>(attack_raid(1, 7, 1000)).defeated, true);

  const auto transaction = connection_->begin();
  const auto active = std::get<Raid>(
      change_hp(*transaction, 1, {.max_hp = 2000, .current_hp = 1500}, kLater));
  transaction->commit();
  EXPECT_EQ(active.max_hp, 2000);
  EXPECT_EQ(active.current_hp, 1500);
  EXPECT_EQ(active.status, "active");
  EXPECT_FALSE(active.defeated_at.has_value());
  EXPECT_FALSE(active.defeated_by_user_id.has_value());
  EXPECT_EQ(integer("SELECT count(*) FROM raid_attacks"), 0);

  const auto zero_transaction = connection_->begin();
  const auto zero = std::get<Raid>(change_hp(
      *zero_transaction, 1, {.max_hp = 2000, .current_hp = 0}, kLater));
  zero_transaction->commit();
  EXPECT_EQ(zero.status, "defeated");
  EXPECT_TRUE(zero.defeated_at == kLater);
  EXPECT_FALSE(zero.defeated_by_user_id.has_value());

  const auto missing_transaction = connection_->begin();
  EXPECT_EQ(
      std::get<http::Error>(change_hp(*missing_transaction, 3,
                                      {.max_hp = 1, .current_hp = 1}, kLater))
          .code,
      "raid_not_found");
}

TEST_F(RaidDatabaseTest, RestoresInitialValues) {
  ASSERT_EQ(std::get<AttackResult>(attack_raid(1, 7, 1000)).defeated, true);
  ASSERT_EQ(std::get<AttackResult>(attack_raid(2, 7, 10)).current_hp, 4990);
  run("UPDATE raids SET max_hp = 9000, current_hp = 9000 WHERE id = 2", {});

  const auto transaction = connection_->begin();
  restore_raids(*transaction);
  transaction->commit();

  EXPECT_EQ(integer("SELECT count(*) FROM raid_attacks"), 0);
  EXPECT_EQ(integer("SELECT count(*) FROM raids WHERE status = 'active' AND "
                    "max_hp = initial_max_hp AND current_hp = initial_max_hp "
                    "AND defeated_at IS NULL AND defeated_by_user_id IS NULL"),
            2);
}

// 攻撃が行のロックを待っている間に、管理 API の変更が先に確定したときは、
// 変更したあとの値から減らすか
TEST_F(RaidDatabaseTest, AttacksValueSetWhileWaitingForLock) {
  const auto holder = connection_->begin();
  holder->execute("SELECT 1 FROM raids WHERE id = 1 FOR UPDATE", {});
  std::variant<AttackResult, http::Error> result = http::Error{};
  const auto other = connect();
  const auto transaction = other->begin();
  const auto pid = transaction->execute("SELECT pg_backend_pid()", {})
                       .rows.at(0)
                       .at(0)
                       .get<std::int32_t>();
  std::jthread attacker([&] {
    result = attack(*transaction, 1, 7, 100, clock_, [] {});
    transaction->commit();
  });
  EXPECT_TRUE(wait_until_blocked(pid));
  static_cast<void>(
      change_hp(*holder, 1, {.max_hp = 500, .current_hp = 300}, kNow));
  holder->commit();
  attacker.join();
  EXPECT_EQ(std::get<AttackResult>(result).current_hp, 200);
  EXPECT_EQ(integer("SELECT count(*) FROM raid_attacks"), 1);
}

}  // namespace
}  // namespace ghost::raid
