#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::limited_item {

// 待ちが終わらないときに、テストを失敗させるまでの時間
inline constexpr auto kGuard = std::chrono::seconds{20};

inline constexpr sim::Clock::TimePoint kStart =
    std::chrono::sys_days{std::chrono::year{2026} / 1 / 1};
inline constexpr sim::Clock::TimePoint kEnd =
    std::chrono::sys_days{std::chrono::year{2027} / 1 / 1};

inline std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-db で動かす");
  }
  return value;
}

inline std::unique_ptr<db::Connection> connect() {
  return db::connect({.host = environment("GHOST_TEST_DB_HOST"),
                      .user = environment("GHOST_TEST_DB_USER"),
                      .password = environment("GHOST_TEST_DB_PASSWORD"),
                      .database = environment("GHOST_TEST_SCHEMA_DB_NAME")});
}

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

  std::int64_t count_reservations(std::int64_t id) {
    return run("SELECT count(*) FROM limited_item_reservations "
               "WHERE limited_item_id = $1",
               {id})
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  // 別の接続のスレッドで action を動かす。
  // ロックを待ち始めたら release を呼び、action を確定するまで待つ。
  // 待ち始めたかを返す。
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
    const auto deadline = std::chrono::steady_clock::now() + kGuard;
    while (std::chrono::steady_clock::now() < deadline) {
      const auto transaction = observer->begin();
      const db::Result result = transaction->execute(
          "SELECT cardinality(pg_blocking_pids($1))", {pid});
      if (result.rows.at(0).at(0).get<std::int32_t>() > 0) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return false;
  }
};

}  // namespace ghost::limited_item
