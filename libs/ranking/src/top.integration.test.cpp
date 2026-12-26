#include "ghost/ranking/top.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

#include "ghost/test_support/clock.hpp"
#include "ghost/test_support/database.hpp"
#include "test_database.hpp"

namespace ghost::ranking {
namespace {

using namespace std::chrono_literals;
using test_support::run;

class TopDatabaseTest : public RankingDatabaseTest {
 protected:
  // ユーザーは 1 から 200 まで。名前は "user-<番号>"
  void SetUp() override {
    RankingDatabaseTest::SetUp();
    run(*connection_, "TRUNCATE users");
    run(
      *connection_,
      "INSERT INTO users (id, name, level, created_at, "
      "access_token_expires_at, refresh_token_expires_at) "
      "SELECT i, 'user-' || i, 1, $1, $2, $2 FROM generate_series(1, 200) "
      "AS i",
      {kStart, kEnd}
    );
  }

  Top read(std::int64_t event_id) {
    const test_support::FixedClock clock{kStart + 7ms};
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    return read_top(*transaction, event_id, clock);
  }
};

TEST_F(TopDatabaseTest, OrdersByScoreThenTimeThenUserId) {
  add_score(1, 50, 100, kStart + 2ms);
  add_score(1, 40, 100, kStart + 2ms);
  add_score(1, 30, 100, kStart + 1ms);
  add_score(1, 20, 200, kStart + 9ms);
  add_score(1, 10, 300, kStart + 9ms);
  add_score(1, 60, 0, kStart);
  // ほかのイベントは入れない
  add_score(2, 70, 999, kStart);

  const Top top = read(1);
  EXPECT_EQ(top.event_id, 1);
  EXPECT_TRUE(top.aggregated_at == kStart + 7ms);
  std::vector<std::int64_t> users;
  users.reserve(top.entries.size());
  for (const TopEntry& entry : top.entries) {
    users.push_back(entry.user_id);
  }
  EXPECT_EQ(users, (std::vector<std::int64_t>{10, 20, 30, 40, 50, 60}));
  EXPECT_EQ(top.entries.at(0).name, "user-10");
  EXPECT_EQ(top.entries.at(0).score, 300);
}

TEST_F(TopDatabaseTest, ReadsOnlyTop100) {
  run(
    *connection_,
    "INSERT INTO ranking_scores (event_id, user_id, best_score, achieved_at) "
    "SELECT 1, i, i, $1 FROM generate_series(1, 150) AS i",
    {kStart}
  );
  const Top top = read(1);
  ASSERT_EQ(top.entries.size(), 100U);
  EXPECT_EQ(top.entries.front().user_id, 150);
  EXPECT_EQ(top.entries.back().user_id, 51);
  EXPECT_TRUE(read(2).entries.empty());
}

}  // namespace
}  // namespace ghost::ranking
