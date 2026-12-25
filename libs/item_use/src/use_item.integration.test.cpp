#include "ghost/item_use/use_item.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <future>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/sim/adjustable_clock.hpp"

namespace ghost::item_use {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};
constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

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

// ロックを待っている接続が現れるまで待つ。期限までに現れなければ false を返す。
bool wait_for_blocked(db::Connection& connection) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto blocked = connection.begin()
                             ->execute(
                                 "SELECT count(*) FROM pg_stat_activity "
                                 "WHERE datname = current_database() "
                                 "AND wait_event_type = 'Lock'",
                                 {})
                             .rows.at(0)
                             .at(0)
                             .get<std::int64_t>();
    if (blocked > 0) {
      return true;
    }
    std::this_thread::sleep_for(1ms);
  }
  return false;
}

class UseItemDatabaseTest : public ::testing::Test {
 protected:
  // kUser に、水薬 5 個の 1、剣の 2、マスターにないアイテムの 4 を、kOther に
  // 水薬 7 個の 3 を入れる。スタミナは、100 秒前に 90 にする
  void SetUp() override {
    run("TRUNCATE users, inventories, staminas", {});
    for (const std::int64_t id : {kUser, kOther}) {
      run("INSERT INTO users (id, name, level, created_at, "
          "access_token_expires_at, refresh_token_expires_at) "
          "VALUES ($1, 'test', 1, $2, $3, $3)",
          {id, kNow, kNow + 24h});
      run("INSERT INTO staminas (user_id, current, updated_at) "
          "VALUES ($1, 90, $2)",
          {id, kNow - 100s});
    }
    run("INSERT INTO inventories "
        "(item_uid, user_id, item_id, quantity, acquired_at) VALUES "
        "(1, $1, 4001, 5, $3), (2, $1, 1001, 1, $3), (3, $2, 4001, 7, $3), "
        "(4, $1, 9999, 1, $3)",
        {kUser, kOther, kNow});
    clock_.set_fixed(kNow);
  }

  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  std::int64_t integer(const std::string& sql,
                       const std::vector<db::Value>& params) {
    return connection_->begin()
        ->execute(sql, params)
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  // 枠の数。枠がなければ 0
  std::int64_t quantity(std::int64_t item_uid) {
    return integer(
        "SELECT COALESCE(sum(quantity), 0)::bigint FROM inventories "
        "WHERE item_uid = $1",
        {item_uid});
  }

  // DB に書いたスタミナ
  std::int64_t stamina(std::int64_t user_id) {
    return integer("SELECT current::bigint FROM staminas WHERE user_id = $1",
                   {user_id});
  }

  // 処理を最後まで進める。遅延は注入しない。
  // 本文は JSON なので、番号と取り違えにくい
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  http::Response use(const std::string& item_uid, const std::string& body,
                     db::Connection& connection) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->parameters = {{"item_uid", item_uid}};
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(kUser)}};
    exchange->request.body = body;
    server::Step step = use_item_handler(items_, clock_)(exchange);
    step = std::get<server::Offload>(step.action).work(connection)();
    if (auto* wait = std::get_if<server::Wait>(&step.action)) {
      return std::get<http::Response>(wait->next().action);
    }
    return std::get<http::Response>(step.action);
  }
  http::Response use(const std::string& item_uid, const std::string& body) {
    return use(item_uid, body, *connection_);
  }

  const sim::SystemClock system_clock_;
  sim::AdjustableClock clock_{system_clock_};
  std::unique_ptr<db::Connection> connection_ = connect();
  const master::Items items_ = make_items();

 private:
  master::Items make_items() {
    run("TRUNCATE items", {});
    run("INSERT INTO items "
        "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
        "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
        "(4001, '水薬', 'consumable', 1, 99, 10)",
        {});
    return master::Items(*connection_);
  }
};

void expect_error(const http::Response& response, int status,
                  const std::string& code) {
  EXPECT_EQ(response.status, status) << response.body;
  EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"], code);
}

TEST_F(UseItemDatabaseTest, RecoversStaminaAboveMaxAndRemovesEmptySlot) {
  const http::Response first = use("1", R"({"quantity":1})");
  ASSERT_EQ(first.status, 200) << first.body;
  EXPECT_EQ(nlohmann::json::parse(first.body),
            nlohmann::json({{"item_uid", 1},
                            {"remaining_quantity", 4},
                            {"stamina",
                             {{"current", 100},
                              {"max", 100},
                              {"recover_interval_seconds", 300},
                              {"next_recover_at", nullptr}}}}));
  EXPECT_EQ(quantity(1), 4);
  EXPECT_EQ(stamina(kUser), 100);

  const auto last = nlohmann::json::parse(use("1", R"({"quantity":4})").body);
  EXPECT_EQ(last["remaining_quantity"], 0);
  EXPECT_EQ(last["stamina"]["current"], 140);
  EXPECT_EQ(
      integer("SELECT count(*) FROM inventories WHERE item_uid = $1", {1}), 0);
  EXPECT_EQ(stamina(kUser), 140);
  EXPECT_EQ(quantity(3), 7);
  EXPECT_EQ(stamina(kOther), 90);
  expect_error(use("1", R"({"quantity":1})"), 404, "item_not_found");
}

TEST_F(UseItemDatabaseTest, KeepsPartOfRecoveryInterval) {
  run("UPDATE staminas SET current = 50 WHERE user_id = $1", {kUser});
  // 400 秒で 1 回復し、残りの 100 秒を持ち越す
  clock_.set_fixed(kNow + 300s);
  const auto used = nlohmann::json::parse(use("1", R"({"quantity":1})").body);
  EXPECT_EQ(used["stamina"]["current"], 61);
  EXPECT_EQ(used["stamina"]["next_recover_at"], "2026-01-02T00:08:20.000Z");
}

TEST_F(UseItemDatabaseTest, ChecksInOrderWithoutChange) {
  // 本文の誤りは、枠がないことより先に返す
  for (const std::string body :
       {"", "[]", "{}", R"({"quantity":0})", R"({"quantity":100})",
        R"({"quantity":1.0})", R"({"quantity":"1"})"}) {
    SCOPED_TRACE(body);
    expect_error(use("5", body), 400, "invalid_parameter");
  }
  expect_error(use("0", R"({"quantity":1})"), 400, "invalid_parameter");
  expect_error(use("5", R"({"quantity":99})"), 404, "item_not_found");
  // ほかのユーザーの枠
  expect_error(use("3", R"({"quantity":1})"), 404, "item_not_found");
  // 数も足りないが、使えないことを先に返す
  expect_error(use("2", R"({"quantity":2})"), 422, "item_not_usable");
  expect_error(use("1", R"({"quantity":6})"), 422, "insufficient_quantity");
  EXPECT_THROW(use("4", R"({"quantity":1})"), std::runtime_error);

  EXPECT_EQ(quantity(1), 5);
  EXPECT_EQ(quantity(2), 1);
  EXPECT_EQ(quantity(3), 7);
  EXPECT_EQ(stamina(kUser), 90);
}

TEST_F(UseItemDatabaseTest, FailureKeepsBothSlotAndStamina) {
  // スタミナが列の範囲を超える
  run("UPDATE staminas SET current = 2147483640 WHERE user_id = $1", {kUser});
  EXPECT_THROW(use("1", R"({"quantity":1})"), std::runtime_error);
  EXPECT_EQ(quantity(1), 5);
  EXPECT_EQ(stamina(kUser), 2'147'483'640);

  // 枠を変える所で失敗しても、スタミナは戻る
  run("UPDATE staminas SET current = 90 WHERE user_id = $1", {kUser});
  run("CREATE FUNCTION fail_change() RETURNS trigger LANGUAGE plpgsql AS "
      "'BEGIN RAISE EXCEPTION ''test''; END'",
      {});
  run("CREATE TRIGGER fail_change BEFORE UPDATE ON inventories "
      "FOR EACH ROW EXECUTE FUNCTION fail_change()",
      {});
  EXPECT_THROW(use("1", R"({"quantity":1})"), std::exception);
  run("DROP TRIGGER fail_change ON inventories", {});
  run("DROP FUNCTION fail_change()", {});
  EXPECT_EQ(quantity(1), 5);
  EXPECT_EQ(stamina(kUser), 90);
}

TEST_F(UseItemDatabaseTest, WaitsForOtherUseOfSameUser) {
  const auto holder = connect();
  auto first = holder->begin();
  ASSERT_TRUE(std::holds_alternative<UsedItem>(
      use_item(*first, items_, kUser, 1, 3, clock_)));

  const auto worker = connect();
  auto second = std::async(std::launch::async, [&] {
    return use("1", R"({"quantity":2})", *worker).body;
  });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  first->commit();

  const auto used = nlohmann::json::parse(second.get());
  EXPECT_EQ(used["remaining_quantity"], 0) << used;
  EXPECT_EQ(used["stamina"]["current"], 140);
  EXPECT_EQ(quantity(1), 0);
}

TEST_F(UseItemDatabaseTest, RecoversForTimeSpentWaitingForLock) {
  run("UPDATE staminas SET current = 50, updated_at = $2 WHERE user_id = $1",
      {kUser, kNow});
  const auto holder = connect();
  auto locked = holder->begin();
  locked->execute("SELECT id FROM users WHERE id = $1 FOR UPDATE", {kUser});
  const auto worker = connect();
  auto used = std::async(std::launch::async, [&] {
    return use("1", R"({"quantity":1})", *worker).body;
  });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  clock_.set_fixed(kNow + 300s);
  locked->commit();
  EXPECT_EQ(nlohmann::json::parse(used.get())["stamina"]["current"], 61);
}

}  // namespace
}  // namespace ghost::item_use
