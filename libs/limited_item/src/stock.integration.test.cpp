#include "ghost/limited_item/stock.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "ghost/test_support/database.hpp"
#include "test_database.hpp"

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;
using test_support::blocks_until;
using test_support::run;

class StockDatabaseTest : public LimitedItemDatabaseTest {
 protected:
  // 予約を 3 つ足し、そのうち 1 つを購入済みにする。
  void add_records(std::int64_t id) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    for (const std::int64_t user_id : {1, 2, 3}) {
      add_reservation(*transaction, id, user_id);
    }
    transaction->execute(
      "UPDATE limited_item_reservations SET purchased_at = $2 "
      "WHERE limited_item_id = $1 AND user_id = 1",
      {id, kStart}
    );
    transaction->execute(
      "UPDATE limited_item_stocks SET sold_count = 1 "
      "WHERE limited_item_id = $1",
      {id}
    );
    transaction->commit();
  }

  std::variant<LimitedItem, http::Error> change(
    std::int64_t id,
    const StockChange& change
  ) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    std::variant<LimitedItem, http::Error> result =
      change_stock(*transaction, id, change);
    transaction->commit();
    return result;
  }

  void restore() {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    restore_stocks(*transaction);
    transaction->commit();
  }

  // 何も変えずに読む、今の値。
  nlohmann::json state(std::int64_t id) {
    return to_json(std::get<LimitedItem>(change(id, {})), "none");
  }

  // Error を返し、値も記録も変わらないかを確かめる。
  void expect_rejected(
    std::int64_t id,
    const StockChange& change,
    int status,
    const std::string& code
  ) {
    const nlohmann::json before = state(1);
    const std::int64_t records = count_reservations(1);
    const std::variant<LimitedItem, http::Error> result =
      this->change(id, change);
    const auto* error = std::get_if<http::Error>(&result);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->status, status);
    EXPECT_EQ(error->code, code);
    EXPECT_NE(error->message, "");
    EXPECT_EQ(state(1), before);
    EXPECT_EQ(count_reservations(1), records);
  }
};

TEST_F(StockDatabaseTest, ChangesOnlyGivenFields) {
  add_records(1);
  const nlohmann::json other = state(2);
  nlohmann::json expected = state(1);
  EXPECT_EQ(
    expected, nlohmann::json(
                {{"id", 1},
                 {"item_id", 1001},
                 {"price_paid_gems", 100},
                 {"stock_total", 10},
                 {"reserved_count", 3},
                 {"sold_count", 1},
                 {"remaining", 7},
                 {"sale_starts_at", "2026-01-01T00:00:00.000Z"},
                 {"sale_ends_at", "2027-01-01T00:00:00.000Z"},
                 {"my_status", "none"}}
              )
  );

  const auto expect_changed =
    [&](const StockChange& change, const nlohmann::json& patch) {
      SCOPED_TRACE(patch.dump());
      expected.update(patch);
      // 返す値と、あとから読む値の両方
      EXPECT_EQ(
        to_json(std::get<LimitedItem>(this->change(1, change)), "none"),
        expected
      );
      EXPECT_EQ(state(1), expected);
    };
  expect_changed(
    {.stock_total = 1'000'000'000},
    {{"stock_total", 1'000'000'000}, {"remaining", 999'999'997}}
  );
  expect_changed(
    {.price_paid_gems = 1'000'000'000'000'000},
    {{"price_paid_gems", 1'000'000'000'000'000}}
  );
  expect_changed(
    {.sale_starts_at = kEnd - 1ms},
    {{"sale_starts_at", "2026-12-31T23:59:59.999Z"}}
  );
  expect_changed(
    {.sale_ends_at = kEnd + 1ms}, {{"sale_ends_at", "2027-01-01T00:00:00.001Z"}}
  );
  // 今の期間と重ならない期間にも、1 回で動かせる
  expect_changed(
    {.sale_starts_at = kStart - 48h, .sale_ends_at = kStart - 24h},
    {{"sale_starts_at", "2025-12-30T00:00:00.000Z"},
     {"sale_ends_at", "2025-12-31T00:00:00.000Z"}}
  );

  EXPECT_EQ(count_reservations(1), 3);
  EXPECT_EQ(state(2), other);
}

// 読むときに切り捨てるミリ秒未満も、省いた日時では残るか
TEST_F(StockDatabaseTest, KeepsOmittedPeriodToMicrosecond) {
  constexpr db::Timestamp kPreciseStart = kStart + 500us;
  constexpr db::Timestamp kPreciseEnd = kEnd + 500us;
  run(
    *connection_,
    "UPDATE limited_item_stocks SET sale_starts_at = $1, sale_ends_at = $2",
    {kPreciseStart, kPreciseEnd}
  );
  // 1 つだけ指定したときは、もう片方も残る
  const auto expect_period = [this](
                               const StockChange& change,
                               db::Timestamp starts_at, db::Timestamp ends_at
                             ) {
    ASSERT_TRUE(std::holds_alternative<LimitedItem>(this->change(1, change)));
    const db::Result result = run(
      *connection_,
      "SELECT sale_starts_at, sale_ends_at FROM limited_item_stocks "
      "WHERE limited_item_id = 1"
    );
    const db::Row& row = result.rows.at(0);
    EXPECT_TRUE(row.at(0).get<db::Timestamp>() == starts_at);
    EXPECT_TRUE(row.at(1).get<db::Timestamp>() == ends_at);
  };
  ASSERT_NO_FATAL_FAILURE(
    expect_period({.stock_total = 5}, kPreciseStart, kPreciseEnd)
  );
  ASSERT_NO_FATAL_FAILURE(
    expect_period({.sale_starts_at = kStart + 1ms}, kStart + 1ms, kPreciseEnd)
  );
  ASSERT_NO_FATAL_FAILURE(
    expect_period({.sale_ends_at = kEnd + 1ms}, kStart + 1ms, kEnd + 1ms)
  );
}

TEST_F(StockDatabaseTest, ClearsRecordsOfOneItem) {
  add_records(1);
  add_records(2);
  // 消す前の予約数の 3 より小さくできる
  const std::variant<LimitedItem, http::Error> result =
    change(1, {.stock_total = 0, .clear_records = true});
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
    expect_rejected(3, {.stock_total = 1}, 404, "limited_item_not_found")
  );
}

TEST_F(StockDatabaseTest, RejectsPeriodThatDoesNotStartBeforeEnd) {
  add_records(1);
  for (const StockChange& change :
       {StockChange{.sale_starts_at = kEnd, .clear_records = true},
        StockChange{.sale_ends_at = kStart},
        StockChange{.sale_starts_at = kStart, .sale_ends_at = kStart},
        StockChange{.sale_starts_at = kEnd, .sale_ends_at = kStart}}) {
    ASSERT_NO_FATAL_FAILURE(
      expect_rejected(1, change, 400, "invalid_parameter")
    );
  }
}

TEST_F(StockDatabaseTest, RejectsStockBelowReservedCount) {
  add_records(1);
  ASSERT_NO_FATAL_FAILURE(expect_rejected(
    1, {.stock_total = 2, .price_paid_gems = 1}, 409, "stock_below_reserved"
  ));
  EXPECT_EQ(
    std::get<LimitedItem>(change(1, {.stock_total = 3})).stock_total, 3
  );
}

TEST_F(StockDatabaseTest, RestoresInitialValuesOfAllItems) {
  const nlohmann::json first = state(1);
  const nlohmann::json second = state(2);
  for (const std::int64_t id : {1, 2}) {
    add_records(id);
    change(
      id, {.stock_total = 3,
           .price_paid_gems = 0,
           .sale_starts_at = kStart - 48h,
           .sale_ends_at = kStart - 24h}
    );
  }
  restore();
  EXPECT_EQ(state(1), first);
  EXPECT_EQ(state(2), second);
  EXPECT_EQ(count_reservations(1), 0);
  EXPECT_EQ(count_reservations(2), 0);
}

TEST_F(StockDatabaseTest, FailsToRestoreItemWithoutInitialValues) {
  run(*connection_, "DELETE FROM limited_items WHERE id = 2");
  EXPECT_THROW(restore(), std::runtime_error);
}

// 在庫の行を待っている間に確定した予約も、数と一緒に消えるか
TEST_F(StockDatabaseTest, RemovesReservationCommittedWhileWaiting) {
  bool changed = false;
  const std::vector<std::function<void(db::Transaction&)>> actions = {
    restore_stocks, [&changed](db::Transaction& transaction) {
      changed = std::holds_alternative<LimitedItem>(
        change_stock(transaction, 1, {.clear_records = true})
      );
    }
  };
  for (std::size_t i = 0; i < actions.size(); ++i) {
    SCOPED_TRACE(i);
    const std::unique_ptr<db::Transaction> holder = connection_->begin();
    add_reservation(*holder, 1, 1);
    EXPECT_TRUE(blocks_until(actions.at(i), [&] { holder->commit(); }));
    EXPECT_EQ(count_reservations(1), 0);
    EXPECT_EQ(state(1)["reserved_count"], 0);
  }
  EXPECT_TRUE(changed);
}

// 在庫の判定に、待っている間に確定した予約数を使うか
TEST_F(StockDatabaseTest, ComparesStockWithCountCommittedWhileWaiting) {
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  add_reservation(*holder, 1, 1);
  std::string code;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      const std::variant<LimitedItem, http::Error> result =
        change_stock(transaction, 1, {.stock_total = 0});
      if (const auto* error = std::get_if<http::Error>(&result)) {
        code = error->code;
      }
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(code, "stock_below_reserved");
  EXPECT_EQ(state(1)["stock_total"], 10);
}

// 1 を待っている間に、2 を先に取っていないか。
// 先に取ると、1、2 の順に取る処理とデッドロックする
TEST_F(StockDatabaseTest, LocksItemsInOrderOfId) {
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  add_reservation(*holder, 1, 1);
  EXPECT_TRUE(blocks_until(restore_stocks, [&] {
    EXPECT_NO_THROW(holder->execute(
      "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = 2 "
      "FOR UPDATE NOWAIT",
      {}
    ));
    holder->commit();
  }));
}

}  // namespace
}  // namespace ghost::limited_item
