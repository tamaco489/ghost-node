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

namespace ghost::ranking {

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

class RankingDatabaseTest : public ::testing::Test {
 protected:
  // ランキングのイベントは 1 と 2。表の中の行の並びは、番号の逆にする
  void SetUp() override {
    run("TRUNCATE ranking_events, ranking_scores, ranking_initial_scores", {});
    run("INSERT INTO ranking_events (event_id) VALUES (2), (1)", {});
  }

  // 1 つの SQL だけのトランザクションを確定し、結果を返す。
  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  void add_score(std::int64_t event_id, std::int64_t user_id,
                 std::int64_t score, sim::Clock::TimePoint achieved_at,
                 const std::string& table = "ranking_scores") {
    run("INSERT INTO " + table +
            " (event_id, user_id, best_score, achieved_at) "
            "VALUES ($1, $2, $3, $4)",
        {event_id, user_id, score, achieved_at});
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

}  // namespace ghost::ranking
