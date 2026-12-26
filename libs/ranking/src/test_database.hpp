#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "ghost/db/connection.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/test_support/database.hpp"

namespace ghost::ranking {

inline constexpr sim::Clock::TimePoint kStart =
    std::chrono::sys_days{std::chrono::year{2026} / 1 / 1};
inline constexpr sim::Clock::TimePoint kEnd =
    std::chrono::sys_days{std::chrono::year{2027} / 1 / 1};

class RankingDatabaseTest : public ::testing::Test {
 protected:
  // ランキングのイベントは 1 と 2。表の中の行の並びは、番号の逆にする
  void SetUp() override {
    test_support::run(
        *connection_,
        "TRUNCATE ranking_events, ranking_scores, ranking_initial_scores");
    test_support::run(*connection_,
                      "INSERT INTO ranking_events (event_id) VALUES (2), (1)");
  }

  void add_score(std::int64_t event_id, std::int64_t user_id,
                 std::int64_t score, sim::Clock::TimePoint achieved_at,
                 const std::string& table = "ranking_scores") {
    test_support::run(*connection_,
                      "INSERT INTO " + table +
                          " (event_id, user_id, best_score, achieved_at) "
                          "VALUES ($1, $2, $3, $4)",
                      {event_id, user_id, score, achieved_at});
  }

  std::unique_ptr<db::Connection> connection_ = test_support::connect();
};

}  // namespace ghost::ranking
