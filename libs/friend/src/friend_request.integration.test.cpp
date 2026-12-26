#include "ghost/friend/friend_request.hpp"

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
#include <variant>
#include <vector>

namespace ghost::friends {
namespace {

using namespace std::chrono_literals;
using RequestResult = std::variant<FriendRequest, http::Error>;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr auto kGuard = 20s;

constexpr sim::Clock::TimePoint kNow =
    std::chrono::sys_days{2026y / 1 / 1} + 1ms;

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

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

// Error の code。申請できていれば空。
std::string code_of(const RequestResult& result) {
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? "" : error->code;
}

class FriendRequestDatabaseTest : public ::testing::Test {
 protected:
  // ユーザー 1〜100 を入れる。フレンドと申請はない
  void SetUp() override {
    run("TRUNCATE users, friendships, friend_requests", {});
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "SELECT id, 'a', 1, $1, $1, $1 FROM generate_series(1, 100) AS id",
        {kNow});
  }

  // 1 つの SQL だけのトランザクションを確定し、結果を返す。
  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  // 申請して確定する。
  RequestResult request(std::int64_t user_id, std::int64_t target_user_id) {
    const auto transaction = connection_->begin();
    auto result = request_friend(*transaction, user_id, target_user_id, clock_);
    transaction->commit();
    return result;
  }

  // user_id と、first から last までのユーザーを、フレンドにする。
  void add_friends(std::int64_t user_id, std::int64_t first,
                   std::int64_t last) {
    run("INSERT INTO friendships (user_id, friend_user_id) "
        "SELECT $1, id FROM generate_series($2, $3) AS id "
        "UNION ALL SELECT id, $1 FROM generate_series($2, $3) AS id",
        {user_id, first, last});
  }

  std::int64_t count(const std::string& table) {
    return run("SELECT count(*) FROM " + table, {})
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

  const FixedClock clock_;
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
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }
};

TEST_F(FriendRequestDatabaseTest, AddsRequest) {
  const auto result = request(1, 2);
  const auto& added = std::get<FriendRequest>(result);
  EXPECT_EQ(added.target_user_id, 2);
  EXPECT_TRUE(added.created_at == kNow);

  const db::Result saved =
      run("SELECT id, from_user_id, target_user_id, status, created_at "
          "FROM friend_requests",
          {});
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
  const auto holder = connection_->begin();
  ASSERT_EQ(code_of(request_friend(*holder, 60, 1, clock_)), "");
  std::string same_user;
  std::string other_user;
  EXPECT_TRUE(blocks_until(
      [&](db::Transaction& transaction) {
        same_user = code_of(request_friend(transaction, 60, 1, clock_));
        other_user = code_of(request_friend(transaction, 61, 1, clock_));
      },
      [&] { holder->commit(); }));
  EXPECT_EQ(same_user, "already_requested");
  EXPECT_EQ(other_user, "friend_limit_reached");
  EXPECT_EQ(count("friend_requests"), 1);
}

// 申請する側の行もロックすると、互いへの申請がデッドロックする
TEST_F(FriendRequestDatabaseTest, DoesNotBlockRequestInOppositeDirection) {
  const auto first = connection_->begin();
  ASSERT_EQ(code_of(request_friend(*first, 1, 2, clock_)), "");
  const auto other = connect();
  const auto second = other->begin();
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
  const auto transaction = connection_->begin();
  clear_friend_requests(*transaction);
  transaction->commit();
  EXPECT_EQ(count("friend_requests"), 0);
  EXPECT_EQ(count("friendships"), 98);
  EXPECT_EQ(code_of(request(60, 1)), "");
}

// 処理中の申請があっても待たず、その申請は残るか
TEST_F(FriendRequestDatabaseTest, ClearDoesNotWaitForPendingRequest) {
  ASSERT_EQ(code_of(request(3, 2)), "");
  const auto pending = connection_->begin();
  ASSERT_EQ(code_of(request_friend(*pending, 1, 2, clock_)), "");
  const auto other = connect();
  const auto clearing = other->begin();
  // 待つと、lock_timeout で例外になる
  EXPECT_NO_THROW(clear_friend_requests(*clearing));
  clearing->commit();
  pending->commit();
  EXPECT_EQ(count("friend_requests"), 1);
}

}  // namespace
}  // namespace ghost::friends
