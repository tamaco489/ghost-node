#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>

#include "ghost/db/connection.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/test_support/database.hpp"

namespace ghost::limited_item {

inline constexpr sim::Clock::TimePoint kStart =
    std::chrono::sys_days{std::chrono::year{2026} / 1 / 1};
inline constexpr sim::Clock::TimePoint kEnd =
    std::chrono::sys_days{std::chrono::year{2027} / 1 / 1};

// 予約の API と同じ順に、在庫の行をロックしてから、予約を 1 つ足す。
inline void add_reservation(db::Transaction& transaction, std::int64_t id,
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

class LimitedItemDatabaseTest : public ::testing::Test {
 protected:
  // 初期値は、1 が在庫 10、価格 100、2 が在庫 20、価格 200。
  // 表の中の行の並びは、番号の逆にする
  void SetUp() override {
    test_support::run(*connection_,
                      "TRUNCATE limited_items, limited_item_stocks, "
                      "limited_item_reservations");
    test_support::run(
        *connection_,
        "INSERT INTO limited_items (id, item_id, price_paid_gems, "
        "stock_total, sale_starts_at, sale_ends_at) "
        "VALUES (2, 1002, 200, 20, $1, $2), (1, 1001, 100, 10, $1, $2)",
        {kStart, kEnd});
    test_support::run(
        *connection_,
        "INSERT INTO limited_item_stocks (limited_item_id, stock_total, "
        "price_paid_gems, sale_starts_at, sale_ends_at, reserved_count, "
        "sold_count) SELECT id, stock_total, price_paid_gems, sale_starts_at, "
        "sale_ends_at, 0, 0 FROM limited_items ORDER BY id DESC");
  }

  std::int64_t count_reservations(std::int64_t id) {
    return test_support::run(*connection_,
                             "SELECT count(*) FROM limited_item_reservations "
                             "WHERE limited_item_id = $1",
                             {id})
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  std::unique_ptr<db::Connection> connection_ = test_support::connect();
};

}  // namespace ghost::limited_item
