#include "ghost/limited_item/stock.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;
using TimePoint = sim::Clock::TimePoint;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr auto kGuard = 20s;

constexpr TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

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

// 予約の API と同じ順に、在庫の行をロックしてから、予約を 1 つ足す。
void reserve(db::Transaction& transaction, std::int64_t id,
             std::int64_t user_id) {
  transaction.execute(
      "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = $1 "
      "FOR UPDATE",
      {id});
  transaction.execute(
      "INSERT INTO limited_item_reservations "
      "(limited_item_id, user_id, reserved_at) VALUES ($1, $2, $3)",
      {id, user_id, kStart});
  transaction.execute(
      "UPDATE limited_item_stocks SET reserved_count = reserved_count + 1 "
      "WHERE limited_item_id = $1",
      {id});
}

class StockDatabaseTest : public ::testing::Test {
 protected:
  // 初期値は、1 が在庫 10、価格 100、2 が在庫 20、価格 200。
  // 表の中の行の並びは、番号の逆にする
  void SetUp() override {
    run("TRUNCATE limited_items, limited_item_stocks, "
        "limited_item_reservations",
        {});
    run("INSERT INTO limited_items (id, item_id, price_paid_gems, "
        "stock_total, sale_starts_at, sale_ends_at) "
        "VALUES (2, 1002, 200, 20, $1, $2), (1, 1001, 100, 10, $1, $2)",
        {kStart, kEnd});
    run("INSERT INTO limited_item_stocks (limited_item_id, stock_total, "
        "price_paid_gems, sale_starts_at, sale_ends_at, reserved_count, "
        "sold_count) SELECT id, stock_total, price_paid_gems, sale_starts_at, "
        "sale_ends_at, 0, 0 FROM limited_items ORDER BY id DESC",
        {});
  }

  // 1 つの SQL だけのトランザクションを確定し、結果を返す。
  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  // 予約を 3 つ足し、そのうち 1 つを購入済みにする。
  void add_records(std::int64_t id) {
    const auto transaction = connection_->begin();
    for (const std::int64_t user_id : {1, 2, 3}) {
      reserve(*transaction, id, user_id);
    }
    transaction->execute(
        "UPDATE limited_item_reservations SET purchased_at = $2 "
        "WHERE limited_item_id = $1 AND user_id = 1",
        {id, kStart});
    transaction->execute(
        "UPDATE limited_item_stocks SET sold_count = 1 "
        "WHERE limited_item_id = $1",
        {id});
    transaction->commit();
  }

  std::variant<LimitedItem, http::Error> change(std::int64_t id,
                                                const StockChange& change) {
    const auto transaction = connection_->begin();
    auto result = change_stock(*transaction, id, change);
    transaction->commit();
    return result;
  }

  void restore() {
    const auto transaction = connection_->begin();
    restore_stocks(*transaction);
    transaction->commit();
  }

  // 何も変えずに読む、今の値。
  nlohmann::json state(std::int64_t id) {
    return to_json(std::get<LimitedItem>(change(id, {})), "none");
  }

  std::int64_t count_reservations(std::int64_t id) {
    return run("SELECT count(*) FROM limited_item_reservations "
               "WHERE limited_item_id = $1",
               {id})
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  // Error を返し、値も記録も変わらないかを確かめる。
  void expect_rejected(std::int64_t id, const StockChange& change, int status,
                       const std::string& code) {
    const auto before = state(1);
    const auto records = count_reservations(1);
    const auto result = this->change(id, change);
    const auto* error = std::get_if<http::Error>(&result);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->status, status);
    EXPECT_EQ(error->code, code);
    EXPECT_NE(error->message, "");
    EXPECT_EQ(state(1), before);
    EXPECT_EQ(count_reservations(1), records);
  }

  // 別の接続のスレッドで action を動かす。ロックを待ち始めたら release を呼び、
  // action を確定するまで待つ。待ち始めたかを返す。
  static bool blocks_until(const std::function<void(db::Transaction&)>& action,
                           const std::function<void()>& release) {
    const auto waiting = connect();
    const auto transaction = waiting->begin();
    const auto pid = transaction->execute("SELECT pg_backend_pid()", {})
                         .rows.at(0)
                         .at(0)
                         .get<std::int32_t>();
    std::string failure;
    std::jthread thread([&] {
      try {
        action(*transaction);
        transaction->commit();
      } catch (const std::exception& error) {
        failure = error.what();
      }
    });
    const bool blocked = wait_until_blocked(pid);
    release();
    thread.join();
    EXPECT_EQ(failure, "");
    return blocked;
  }

  std::unique_ptr<db::Connection> connection_ = connect();

 private:
  // pid の接続が、ロックを待ち始めるまで待つ。
  static bool wait_until_blocked(std::int32_t pid) {
    const auto observer = connect();
    const auto deadline = SteadyClock::now() + kGuard;
    while (SteadyClock::now() < deadline) {
      const auto transaction = observer->begin();
      const db::Result result = transaction->execute(
          "SELECT cardinality(pg_blocking_pids($1))", {pid});
      if (result.rows.at(0).at(0).get<std::int32_t>() > 0) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }
};

TEST_F(StockDatabaseTest, ChangesOnlyGivenFields) {
  add_records(1);
  const auto other = state(2);
  auto expected = state(1);
  EXPECT_EQ(expected,
            nlohmann::json({{"id", 1},
                            {"item_id", 1001},
                            {"price_paid_gems", 100},
                            {"stock_total", 10},
                            {"reserved_count", 3},
                            {"sold_count", 1},
                            {"remaining", 7},
                            {"sale_starts_at", "2026-01-01T00:00:00.000Z"},
                            {"sale_ends_at", "2027-01-01T00:00:00.000Z"},
                            {"my_status", "none"}}));

  const auto expect_changed = [&](const StockChange& change,
                                  const nlohmann::json& patch) {
    SCOPED_TRACE(patch.dump());
    expected.update(patch);
    // 返す値と、あとから読む値の両方
    EXPECT_EQ(to_json(std::get<LimitedItem>(this->change(1, change)), "none"),
              expected);
    EXPECT_EQ(state(1), expected);
  };
  expect_changed({.stock_total = 1'000'000'000},
                 {{"stock_total", 1'000'000'000}, {"remaining", 999'999'997}});
  expect_changed({.price_paid_gems = 1'000'000'000'000'000},
                 {{"price_paid_gems", 1'000'000'000'000'000}});
  expect_changed({.sale_starts_at = kEnd - 1ms},
                 {{"sale_starts_at", "2026-12-31T23:59:59.999Z"}});
  expect_changed({.sale_ends_at = kEnd + 1ms},
                 {{"sale_ends_at", "2027-01-01T00:00:00.001Z"}});
  // 今の期間と重ならない期間にも、1 回で動かせる
  expect_changed({.sale_starts_at = kStart - 48h, .sale_ends_at = kStart - 24h},
                 {{"sale_starts_at", "2025-12-30T00:00:00.000Z"},
                  {"sale_ends_at", "2025-12-31T00:00:00.000Z"}});

  EXPECT_EQ(count_reservations(1), 3);
  EXPECT_EQ(state(2), other);
}

// 読むときに切り捨てるミリ秒未満も、省いた日時では残るか
TEST_F(StockDatabaseTest, KeepsOmittedPeriodToMicrosecond) {
  constexpr db::Timestamp kPreciseStart = kStart + 500us;
  constexpr db::Timestamp kPreciseEnd = kEnd + 500us;
  run("UPDATE limited_item_stocks SET sale_starts_at = $1, sale_ends_at = $2",
      {kPreciseStart, kPreciseEnd});
  // 1 つだけ指定したときは、もう片方も残る
  const auto expect_period = [this](const StockChange& change,
                                    db::Timestamp starts_at,
                                    db::Timestamp ends_at) {
    ASSERT_TRUE(std::holds_alternative<LimitedItem>(this->change(1, change)));
    const db::Result result =
        run("SELECT sale_starts_at, sale_ends_at FROM limited_item_stocks "
            "WHERE limited_item_id = 1",
            {});
    const db::Row& row = result.rows.at(0);
    EXPECT_TRUE(row.at(0).get<db::Timestamp>() == starts_at);
    EXPECT_TRUE(row.at(1).get<db::Timestamp>() == ends_at);
  };
  ASSERT_NO_FATAL_FAILURE(
      expect_period({.stock_total = 5}, kPreciseStart, kPreciseEnd));
  ASSERT_NO_FATAL_FAILURE(expect_period({.sale_starts_at = kStart + 1ms},
                                        kStart + 1ms, kPreciseEnd));
  ASSERT_NO_FATAL_FAILURE(
      expect_period({.sale_ends_at = kEnd + 1ms}, kStart + 1ms, kEnd + 1ms));
}

TEST_F(StockDatabaseTest, ClearsRecordsOfOneItem) {
  add_records(1);
  add_records(2);
  // 消す前の予約数の 3 より小さくできる
  const auto result = change(1, {.stock_total = 0, .clear_records = true});
  const auto& item = std::get<LimitedItem>(result);
  EXPECT_EQ(item.stock_total, 0);
  EXPECT_EQ(item.reserved_count, 0);
  EXPECT_EQ(item.sold_count, 0);
  EXPECT_EQ(state(1), to_json(item, "none"));
  EXPECT_EQ(count_reservations(1), 0);
  EXPECT_EQ(state(2)["reserved_count"], 3);
  EXPECT_EQ(count_reservations(2), 3);
}

TEST_F(StockDatabaseTest, RejectsUnknownItem) {
  ASSERT_NO_FATAL_FAILURE(
      expect_rejected(3, {.stock_total = 1}, 404, "limited_item_not_found"));
}

TEST_F(StockDatabaseTest, RejectsPeriodThatDoesNotStartBeforeEnd) {
  add_records(1);
  for (const StockChange& change :
       {StockChange{.sale_starts_at = kEnd, .clear_records = true},
        StockChange{.sale_ends_at = kStart},
        StockChange{.sale_starts_at = kStart, .sale_ends_at = kStart},
        StockChange{.sale_starts_at = kEnd, .sale_ends_at = kStart}}) {
    ASSERT_NO_FATAL_FAILURE(
        expect_rejected(1, change, 400, "invalid_parameter"));
  }
}

TEST_F(StockDatabaseTest, RejectsStockBelowReservedCount) {
  add_records(1);
  ASSERT_NO_FATAL_FAILURE(
      expect_rejected(1, {.stock_total = 2, .price_paid_gems = 1}, 409,
                      "stock_below_reserved"));
  EXPECT_EQ(std::get<LimitedItem>(change(1, {.stock_total = 3})).stock_total,
            3);
}

TEST_F(StockDatabaseTest, RestoresInitialValuesOfAllItems) {
  const auto first = state(1);
  const auto second = state(2);
  for (const std::int64_t id : {1, 2}) {
    add_records(id);
    change(id, {.stock_total = 3,
                .price_paid_gems = 0,
                .sale_starts_at = kStart - 48h,
                .sale_ends_at = kStart - 24h});
  }
  restore();
  EXPECT_EQ(state(1), first);
  EXPECT_EQ(state(2), second);
  EXPECT_EQ(count_reservations(1), 0);
  EXPECT_EQ(count_reservations(2), 0);
}

TEST_F(StockDatabaseTest, FailsToRestoreItemWithoutInitialValues) {
  run("DELETE FROM limited_items WHERE id = 2", {});
  EXPECT_THROW(restore(), std::runtime_error);
}

// 在庫の行を待っている間に確定した予約も、数と一緒に消えるか
TEST_F(StockDatabaseTest, RemovesReservationCommittedWhileWaiting) {
  bool changed = false;
  const std::vector<std::function<void(db::Transaction&)>> actions = {
      restore_stocks, [&changed](db::Transaction& transaction) {
        changed = std::holds_alternative<LimitedItem>(
            change_stock(transaction, 1, {.clear_records = true}));
      }};
  for (std::size_t i = 0; i < actions.size(); ++i) {
    SCOPED_TRACE(i);
    const auto holder = connection_->begin();
    reserve(*holder, 1, 1);
    EXPECT_TRUE(blocks_until(actions.at(i), [&] { holder->commit(); }));
    EXPECT_EQ(count_reservations(1), 0);
    EXPECT_EQ(state(1)["reserved_count"], 0);
  }
  EXPECT_TRUE(changed);
}

// 在庫の判定に、待っている間に確定した予約数を使うか
TEST_F(StockDatabaseTest, ComparesStockWithCountCommittedWhileWaiting) {
  const auto holder = connection_->begin();
  reserve(*holder, 1, 1);
  std::string code;
  EXPECT_TRUE(blocks_until(
      [&](db::Transaction& transaction) {
        const auto result = change_stock(transaction, 1, {.stock_total = 0});
        if (const auto* error = std::get_if<http::Error>(&result)) {
          code = error->code;
        }
      },
      [&] { holder->commit(); }));
  EXPECT_EQ(code, "stock_below_reserved");
  EXPECT_EQ(state(1)["stock_total"], 10);
}

// 1 を待っている間に、2 を先に取っていないか。先に取ると、1、2 の順に取る
// 処理とデッドロックする
TEST_F(StockDatabaseTest, LocksItemsInOrderOfId) {
  const auto holder = connection_->begin();
  reserve(*holder, 1, 1);
  EXPECT_TRUE(blocks_until(restore_stocks, [&] {
    EXPECT_NO_THROW(holder->execute(
        "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = 2 "
        "FOR UPDATE NOWAIT",
        {}));
    holder->commit();
  }));
}

}  // namespace
}  // namespace ghost::limited_item
