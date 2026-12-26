#include "ghost/friend/friend_request.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>

#include "ghost/test_support/clock.hpp"
#include "ghost/test_support/code_of.hpp"
#include "ghost/test_support/database.hpp"

namespace ghost::friends {
namespace {

using namespace std::chrono_literals;
using test_support::blocks_until;
using test_support::code_of;
using test_support::connect;
using test_support::run;

using RequestResult = std::variant<FriendRequest, http::Error>;

constexpr sim::Clock::TimePoint kNow =
  std::chrono::sys_days{2026y / 1 / 1} + 1ms;

class FriendRequestDatabaseTest : public ::testing::Test {
 protected:
  // ユーザー 1〜100 を入れる。フレンドと申請はない
  void SetUp() override {
    run(*connection_, "TRUNCATE users, friendships, friend_requests");
    run(
      *connection_,
      "INSERT INTO users (id, name, level, created_at, "
      "access_token_expires_at, refresh_token_expires_at) "
      "SELECT id, 'a', 1, $1, $1, $1 FROM generate_series(1, 100) AS id",
      {kNow}
    );
  }

  // 申請して確定する。
  RequestResult request(std::int64_t user_id, std::int64_t target_user_id) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    std::variant<FriendRequest, http::Error> result =
      request_friend(*transaction, user_id, target_user_id, clock_);
    transaction->commit();
    return result;
  }

  // user_id と、first から last までのユーザーを、フレンドにする。
  void add_friends(
    std::int64_t user_id,
    std::int64_t first,
    std::int64_t last
  ) {
    run(
      *connection_,
      "INSERT INTO friendships (user_id, friend_user_id) "
      "SELECT $1, id FROM generate_series($2, $3) AS id "
      "UNION ALL SELECT id, $1 FROM generate_series($2, $3) AS id",
      {user_id, first, last}
    );
  }

  std::int64_t count(const std::string& table) {
    return run(*connection_, "SELECT count(*) FROM " + table)
      .rows.at(0)
      .at(0)
      .get<std::int64_t>();
  }

  const test_support::FixedClock clock_{kNow};
  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(FriendRequestDatabaseTest, AddsRequest) {
  const RequestResult result = request(1, 2);
  const auto& added = std::get<FriendRequest>(result);
  EXPECT_EQ(added.target_user_id, 2);
  EXPECT_TRUE(added.created_at == kNow);

  const db::Result saved = run(
    *connection_,
    "SELECT id, from_user_id, target_user_id, status, created_at "
    "FROM friend_requests"
  );
  ASSERT_EQ(saved.rows.size(), 1);
  const db::Row& row = saved.rows.at(0);
  EXPECT_EQ(row.at(0).get<std::int64_t>(), added.id);
  EXPECT_EQ(row.at(1).get<std::int64_t>(), 1);
  EXPECT_EQ(row.at(2).get<std::int64_t>(), 2);
  EXPECT_EQ(row.at(3).get<std::string>(), "pending");
  EXPECT_TRUE(row.at(4).get<db::Timestamp>() == kNow);
}

TEST_F(FriendRequestDatabaseTest, RejectsWithoutChange) {
  EXPECT_EQ(code_of(request(1, 101)), "user_not_found");
  add_friends(1, 2, 2);
  EXPECT_EQ(code_of(request(1, 2)), "already_friends");
  EXPECT_EQ(code_of(request(2, 1)), "already_friends");
  EXPECT_EQ(count("friend_requests"), 0);
  ASSERT_EQ(code_of(request(1, 3)), "");
  EXPECT_EQ(code_of(request(1, 3)), "already_requested");
  EXPECT_EQ(count("friend_requests"), 1);
}

TEST_F(FriendRequestDatabaseTest, AcceptsRequestsFromBothSides) {
  EXPECT_EQ(code_of(request(1, 2)), "");
  EXPECT_EQ(code_of(request(2, 1)), "");
  EXPECT_EQ(count("friend_requests"), 2);
  EXPECT_EQ(count("friendships"), 0);
}

// フレンドと受け取った申請だけを、合わせて数えるか
TEST_F(FriendRequestDatabaseTest, LimitsFriendsAndReceivedRequests) {
  add_friends(1, 2, 49);
  // 送った申請は、数に入れない
  ASSERT_EQ(code_of(request(1, 60)), "");
  ASSERT_EQ(code_of(request(1, 61)), "");
  EXPECT_EQ(code_of(request(50, 1)), "");
  EXPECT_EQ(code_of(request(51, 1)), "");
  EXPECT_EQ(code_of(request(52, 1)), "friend_limit_reached");
  // 上限に達していても、フレンド、申請済みを先に返す
  EXPECT_EQ(code_of(request(2, 1)), "already_friends");
  EXPECT_EQ(code_of(request(50, 1)), "already_requested");
  // 上限に達したユーザーも、ほかの人には申請できる
  EXPECT_EQ(code_of(request(1, 52)), "");
}

// ロックを待つ間に確定した申請を、二重の申請にも、上限の判定にも使うか
TEST_F(FriendRequestDatabaseTest, SeesRequestCommittedWhileWaitingForLock) {
  add_friends(1, 2, 50);
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  ASSERT_EQ(code_of(request_friend(*holder, 60, 1, clock_)), "");
  std::string same_user;
  std::string other_user;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      same_user = code_of(request_friend(transaction, 60, 1, clock_));
      other_user = code_of(request_friend(transaction, 61, 1, clock_));
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(same_user, "already_requested");
  EXPECT_EQ(other_user, "friend_limit_reached");
  EXPECT_EQ(count("friend_requests"), 1);
}

// 申請する側の行もロックすると、互いへの申請がデッドロックする
TEST_F(FriendRequestDatabaseTest, DoesNotBlockRequestInOppositeDirection) {
  const std::unique_ptr<db::Transaction> first = connection_->begin();
  ASSERT_EQ(code_of(request_friend(*first, 1, 2, clock_)), "");
  const std::unique_ptr<db::Connection> other = connect();
  const std::unique_ptr<db::Transaction> second = other->begin();
  // 待つと、lock_timeout で例外になる
  EXPECT_EQ(code_of(request_friend(*second, 2, 1, clock_)), "");
  second->commit();
  first->commit();
  EXPECT_EQ(count("friend_requests"), 2);
}

TEST_F(FriendRequestDatabaseTest, ClearsRequestsAndKeepsFriendships) {
  add_friends(1, 2, 50);
  ASSERT_EQ(code_of(request(60, 1)), "");
  ASSERT_EQ(code_of(request(1, 60)), "");
  ASSERT_EQ(code_of(request(61, 1)), "friend_limit_reached");
  const std::unique_ptr<db::Transaction> transaction = connection_->begin();
  clear_friend_requests(*transaction);
  transaction->commit();
  EXPECT_EQ(count("friend_requests"), 0);
  EXPECT_EQ(count("friendships"), 98);
  EXPECT_EQ(code_of(request(60, 1)), "");
}

// 処理中の申請があっても待たず、その申請は残るか
TEST_F(FriendRequestDatabaseTest, ClearDoesNotWaitForPendingRequest) {
  ASSERT_EQ(code_of(request(3, 2)), "");
  const std::unique_ptr<db::Transaction> pending = connection_->begin();
  ASSERT_EQ(code_of(request_friend(*pending, 1, 2, clock_)), "");
  const std::unique_ptr<db::Connection> other = connect();
  const std::unique_ptr<db::Transaction> clearing = other->begin();
  // 待つと、lock_timeout で例外になる
  EXPECT_NO_THROW(clear_friend_requests(*clearing));
  clearing->commit();
  pending->commit();
  EXPECT_EQ(count("friend_requests"), 1);
}

}  // namespace
}  // namespace ghost::friends
