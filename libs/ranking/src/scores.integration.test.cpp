#include "ghost/ranking/scores.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "ghost/db/error.hpp"
#include "ghost/test_support/code_of.hpp"
#include "ghost/test_support/database.hpp"
#include "test_database.hpp"

namespace ghost::ranking {
namespace {

using namespace std::chrono_literals;
using test_support::blocks_until;
using test_support::code_of;
using test_support::connect;
using test_support::run;
using SubmitResult = std::variant<ScoreSubmission, http::Error>;

class AdjustedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return time; }

  TimePoint time = kStart + 1ms;
};

const master::Event kEvent{
  .id = 1,
  .name = "ランキング",
  .type = "ranking",
  .starts_at = kStart,
  .ends_at = kEnd
};

class ScoresDatabaseTest : public RankingDatabaseTest {
 protected:
  // 送って確定する。
  SubmitResult submit(
    std::int64_t user_id,
    std::int64_t score,
    const std::function<void()>& wait_in_lock = [] {}
  ) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    std::variant<ScoreSubmission, http::Error> result =
      submit_score(*transaction, kEvent, user_id, score, clock_, wait_in_lock);
    transaction->commit();
    return result;
  }

  MyRank rank_of(std::int64_t user_id, std::int64_t event_id = 1) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    return read_my_rank(*transaction, event_id, user_id);
  }

  std::int64_t best_score(std::int64_t user_id) {
    return run(
             *connection_,
             "SELECT best_score FROM ranking_scores "
             "WHERE event_id = 1 AND user_id = $1",
             {user_id}
    )
      .rows.at(0)
      .at(0)
      .get<std::int64_t>();
  }

  db::Timestamp achieved_at(std::int64_t user_id) {
    return run(
             *connection_,
             "SELECT achieved_at FROM ranking_scores "
             "WHERE event_id = 1 AND user_id = $1",
             {user_id}
    )
      .rows.at(0)
      .at(0)
      .get<db::Timestamp>();
  }

  std::int64_t count_scores() {
    return run(*connection_, "SELECT count(*) FROM ranking_scores")
      .rows.at(0)
      .at(0)
      .get<std::int64_t>();
  }

  AdjustedClock clock_;
};

TEST_F(ScoresDatabaseTest, RegistersFirstScoreEvenIfZero) {
  const auto submission = std::get<ScoreSubmission>(submit(7, 0));
  EXPECT_EQ(submission.event_id, 1);
  EXPECT_EQ(submission.best_score, 0);
  EXPECT_TRUE(submission.updated);
  EXPECT_EQ(best_score(7), 0);
  EXPECT_TRUE(achieved_at(7) == clock_.time);
}

TEST_F(ScoresDatabaseTest, KeepsScoreAndTimeUnlessHigher) {
  ASSERT_EQ(code_of(submit(7, 100)), "");
  clock_.time = kStart + 5ms;
  for (const std::int64_t score : {100, 99, 0}) {
    SCOPED_TRACE(score);
    const auto submission = std::get<ScoreSubmission>(submit(7, score));
    EXPECT_FALSE(submission.updated);
    EXPECT_EQ(submission.best_score, 100);
    EXPECT_EQ(best_score(7), 100);
    EXPECT_TRUE(achieved_at(7) == kStart + 1ms);
  }
  const auto higher = std::get<ScoreSubmission>(submit(7, 101));
  EXPECT_TRUE(higher.updated);
  EXPECT_EQ(higher.best_score, 101);
  EXPECT_TRUE(achieved_at(7) == kStart + 5ms);
  EXPECT_EQ(count_scores(), 1);
}

TEST_F(ScoresDatabaseTest, AcceptsFromStartUntilJustBeforeEnd) {
  clock_.time = kStart - 1ms;
  EXPECT_EQ(code_of(submit(1, 10)), "event_not_active");
  clock_.time = kEnd;
  EXPECT_EQ(code_of(submit(1, 10)), "event_not_active");
  EXPECT_EQ(count_scores(), 0);
  clock_.time = kStart;
  EXPECT_EQ(code_of(submit(1, 10)), "");
  clock_.time = kEnd - 1ms;
  EXPECT_EQ(code_of(submit(2, 10)), "");
  EXPECT_EQ(count_scores(), 2);
}

TEST_F(ScoresDatabaseTest, HoldsLockWhileWaitingAndThenReadsClock) {
  const std::unique_ptr<db::Connection> other = connect();
  std::string sqlstate;
  const SubmitResult result = submit(1, 10, [&] {
    const std::unique_ptr<db::Transaction> transaction = other->begin();
    try {
      transaction->execute(
        "SELECT 1 FROM ranking_events WHERE event_id = 1 FOR UPDATE NOWAIT", {}
      );
    } catch (const db::Error& error) {
      sqlstate = error.sqlstate();
    }
    // 待つ間に、開催が終わる
    clock_.time = kEnd;
  });
  // lock_not_available
  EXPECT_EQ(sqlstate, "55P03");
  EXPECT_EQ(code_of(result), "event_not_active");
  EXPECT_EQ(count_scores(), 0);
}

// ロックを待つ間に確定した、同じ人のスコアを、判定に使うか
TEST_F(ScoresDatabaseTest, KeepsHighestScoreOfSameUserSentConcurrently) {
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  holder->execute(
    "SELECT 1 FROM ranking_events WHERE event_id = 1 FOR UPDATE", {}
  );
  holder->execute(
    "INSERT INTO ranking_scores (event_id, user_id, best_score, achieved_at) "
    "VALUES (1, 1, 100, $1)",
    {kStart}
  );
  std::optional<bool> updated;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      const std::variant<ScoreSubmission, http::Error> result =
        submit_score(transaction, kEvent, 1, 50, clock_, [] {});
      updated = std::get<ScoreSubmission>(result).updated;
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(updated, std::optional<bool>(false));
  EXPECT_EQ(best_score(1), 100);
  EXPECT_TRUE(achieved_at(1) == kStart);
}

TEST_F(ScoresDatabaseTest, OrdersByScoreThenTimeThenUserId) {
  // 順位は、次の順に並ぶ。
  // 10、20、30 (同じ点で、時刻の早い順)、
  // 40 (同じ点と時刻で、user_id の小さい順)、50 (同じ点と時刻)
  add_score(1, 50, 100, kStart + 2ms);
  add_score(1, 40, 100, kStart + 2ms);
  add_score(1, 30, 100, kStart + 1ms);
  add_score(1, 20, 200, kStart + 9ms);
  add_score(1, 10, 300, kStart + 9ms);
  add_score(1, 60, 0, kStart);
  // ほかのイベントは数えない
  add_score(2, 70, 999, kStart);

  struct Expected {
    std::int64_t user_id;
    std::int64_t rank;
    std::int64_t score;
  };
  for (const Expected& expected :
       {Expected{10, 1, 300}, Expected{20, 2, 200}, Expected{30, 3, 100},
        Expected{40, 4, 100}, Expected{50, 5, 100}, Expected{60, 6, 0}}) {
    SCOPED_TRACE(expected.user_id);
    const MyRank rank = rank_of(expected.user_id);
    EXPECT_EQ(rank.event_id, 1);
    EXPECT_EQ(rank.rank, expected.rank);
    EXPECT_EQ(rank.score, expected.score);
    EXPECT_EQ(rank.total_participants, 6);
  }
}

TEST_F(ScoresDatabaseTest, ReturnsNullsWithoutScore) {
  add_score(1, 10, 300, kStart);
  const MyRank rank = rank_of(99);
  EXPECT_FALSE(rank.rank.has_value());
  EXPECT_FALSE(rank.score.has_value());
  EXPECT_EQ(rank.total_participants, 1);
  EXPECT_EQ(rank_of(99, 2).total_participants, 0);
}

TEST_F(ScoresDatabaseTest, ReflectsSubmittedScoreImmediately) {
  add_score(1, 10, 300, kStart);
  EXPECT_EQ(rank_of(7).total_participants, 1);
  ASSERT_EQ(code_of(submit(7, 301)), "");
  const MyRank rank = rank_of(7);
  EXPECT_EQ(rank.rank, 1);
  EXPECT_EQ(rank.score, 301);
  EXPECT_EQ(rank.total_participants, 2);
  EXPECT_EQ(rank_of(10).rank, 2);
}

TEST_F(ScoresDatabaseTest, RestoresInitialScores) {
  add_score(1, 10, 300, kStart, "ranking_initial_scores");
  add_score(1, 20, 200, kStart, "ranking_initial_scores");
  add_score(2, 10, 5, kStart, "ranking_initial_scores");
  ASSERT_EQ(code_of(submit(10, 400)), "");
  ASSERT_EQ(code_of(submit(30, 1)), "");
  {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    restore_scores(*transaction);
    transaction->commit();
  }
  EXPECT_EQ(count_scores(), 3);
  EXPECT_EQ(best_score(10), 300);
  EXPECT_EQ(rank_of(10).rank, 1);
  EXPECT_FALSE(rank_of(30).rank.has_value());
  EXPECT_EQ(rank_of(10, 2).score, 5);
}

}  // namespace
}  // namespace ghost::ranking
