#include "ghost/auth/auth.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "ghost/auth/token_refresh_handler.hpp"
#include "ghost/db/connection.hpp"

namespace ghost::auth {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;
using TimePoint = sim::Clock::TimePoint;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr auto kGuard = 20s;

constexpr TimePoint kNow =
    std::chrono::sys_days{2026y / 1 / 2} + 3h + 4min + 5s + 678ms;
constexpr TimePoint kFar = std::chrono::sys_days{2099y / 12 / 31};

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

struct Expirations {
  db::Timestamp access;
  db::Timestamp refresh;
};

// 失敗なら code、成功なら空を返す。失敗の形も確かめる。
template <typename T>
std::string error_code(const std::variant<T, http::Error>& result) {
  const auto* error = std::get_if<http::Error>(&result);
  if (error == nullptr) {
    return "";
  }
  EXPECT_EQ(error->status, 401);
  EXPECT_EQ(error->headers.size(), 1);
  for (const http::Header& header : error->headers) {
    EXPECT_EQ(header.name, "WWW-Authenticate");
    EXPECT_EQ(header.value, "Bearer");
  }
  return error->code;
}

class AuthDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override { run("TRUNCATE users", {}); }

  // 1 つの SQL だけのトランザクションを確定し、結果を返す。
  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  void insert_user(std::int64_t id, db::Timestamp access,
                   db::Timestamp refresh) {
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES ($1, 'test', 1, $2, $3, $4)",
        {id, kNow, access, refresh});
  }

  Expirations expirations(std::int64_t id) {
    const db::Result result =
        run("SELECT access_token_expires_at, refresh_token_expires_at "
            "FROM users WHERE id = $1",
            {id});
    const db::Row& row = result.rows.at(0);
    return {.access = row.at(0).get<db::Timestamp>(),
            .refresh = row.at(1).get<db::Timestamp>()};
  }

  std::variant<std::int64_t, http::Error> authenticate_with(
      const std::string& authorization, TimePoint now) {
    const auto transaction = connection_->begin();
    return authenticate(*transaction, &authorization, now);
  }

  std::variant<RefreshedToken, http::Error> refresh_and_commit(
      std::int64_t user_id, TimePoint now) {
    const auto transaction = connection_->begin();
    auto result = refresh(*transaction, user_id, now);
    transaction->commit();
    return result;
  }

  // 別の接続のスレッドで action を動かす。ロックを待ち始めたら release を呼び、
  // action を確定するまで待つ。待ち始めたかを返す。
  bool blocks_until(const std::function<void(db::Transaction&)>& action,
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

TEST_F(AuthDatabaseTest, AuthenticatesValidToken) {
  constexpr std::int64_t kLargeId = 9'000'000'000;
  insert_user(1, kNow + 1ms, kFar);
  insert_user(kLargeId, kFar, kFar);

  const auto small = authenticate_with("Bearer user-1", kNow);
  ASSERT_EQ(error_code(small), "");
  EXPECT_EQ(std::get<std::int64_t>(small), 1);

  const auto large = authenticate_with("bearer user-9000000000", kNow);
  ASSERT_EQ(error_code(large), "");
  EXPECT_EQ(std::get<std::int64_t>(large), kLargeId);
}

TEST_F(AuthDatabaseTest, RejectsMissingOrMalformedHeader) {
  insert_user(1, kFar, kFar);
  {
    const auto transaction = connection_->begin();
    EXPECT_EQ(error_code(authenticate(*transaction, nullptr, kNow)),
              "unauthorized");
  }
  for (const std::string value :
       {"", "user-1", "Basic user-1", "Bearer user-abc", "Bearer user-01",
        "Bearer refresh-1", "Bearer user-9223372036854775808"}) {
    SCOPED_TRACE(value);
    EXPECT_EQ(error_code(authenticate_with(value, kNow)), "unauthorized");
  }
}

TEST_F(AuthDatabaseTest, RejectsUnknownUser) {
  insert_user(1, kFar, kFar);
  EXPECT_EQ(error_code(authenticate_with("Bearer user-2", kNow)),
            "unauthorized");
  EXPECT_EQ(error_code(refresh_and_commit(2, kNow)), "unauthorized");
}

TEST_F(AuthDatabaseTest, AccessTokenExpiresAtExactTime) {
  // リフレッシュトークンの期限は、認証に影響しない
  insert_user(1, kNow, kNow - 1h);
  EXPECT_EQ(error_code(authenticate_with("Bearer user-1", kNow - 1ms)), "");
  EXPECT_EQ(error_code(authenticate_with("Bearer user-1", kNow)),
            "token_expired");
  EXPECT_EQ(error_code(authenticate_with("Bearer user-1", kNow + 1ms)),
            "token_expired");
}

TEST_F(AuthDatabaseTest, RefreshedTokenExpiresAfterExactly24Hours) {
  // 今の期限が切れていても、24 時間より先でも、同じ期限になる
  for (const TimePoint before : {TimePoint{kNow - 1h}, kFar}) {
    SCOPED_TRACE(before.time_since_epoch().count());
    run("TRUNCATE users", {});
    insert_user(1, before, kFar);
    insert_user(2, before, kFar);

    const auto result = refresh_and_commit(1, kNow);
    ASSERT_EQ(error_code(result), "");
    const auto& token = std::get<RefreshedToken>(result);
    EXPECT_EQ(token.access_token, "user-1");
    EXPECT_TRUE(token.expires_at == kNow + 24h);

    const std::string authorization = "Bearer " + token.access_token;
    EXPECT_EQ(error_code(authenticate_with(authorization, kNow + 24h - 1ms)),
              "");
    EXPECT_EQ(error_code(authenticate_with(authorization, kNow + 24h)),
              "token_expired");

    const Expirations refreshed = expirations(1);
    EXPECT_TRUE(refreshed.access == kNow + 24h);
    EXPECT_TRUE(refreshed.refresh == kFar);
    const Expirations other = expirations(2);
    EXPECT_TRUE(other.access == before);
    EXPECT_TRUE(other.refresh == kFar);
  }
}

// 処理を最後まで進め、応答の期限が、確定した期限と同じかを確かめる
TEST_F(AuthDatabaseTest, HandlerReturnsCommittedExpiration) {
  class FixedClock final : public sim::Clock {
   public:
    [[nodiscard]] TimePoint now() const override { return kNow; }
  };
  insert_user(1, kNow, kFar);
  const FixedClock clock;
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.body = R"({"refresh_token":"refresh-1"})";

  const server::Step first = token_refresh_handler(clock)(exchange);
  const server::Step second =
      std::get<server::Offload>(first.action).work(*connection_)();
  // 遅延を待つ前に、確定している
  const Expirations committed = expirations(1);
  EXPECT_TRUE(committed.access == kNow + 24h);
  EXPECT_TRUE(committed.refresh == kFar);

  const server::Step last = std::get<server::Wait>(second.action).next();
  const auto& response = std::get<http::Response>(last.action);
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"access_token", "user-1"},
                            {"expires_at", "2026-01-03T03:04:05.678Z"}}));
}

TEST_F(AuthDatabaseTest, ExpiredRefreshTokenKeepsAccessToken) {
  const TimePoint access = kNow + 1h;
  insert_user(1, access, kNow);

  EXPECT_EQ(error_code(refresh_and_commit(1, kNow)), "refresh_token_expired");
  EXPECT_TRUE(expirations(1).access == access);
  EXPECT_TRUE(expirations(1).refresh == kNow);

  EXPECT_EQ(error_code(refresh_and_commit(1, kNow - 1ms)), "");
  EXPECT_TRUE(expirations(1).access == kNow - 1ms + 24h);
}

TEST_F(AuthDatabaseTest, RefreshIsUndoneWithoutCommit) {
  insert_user(1, kNow, kFar);
  {
    const auto transaction = connection_->begin();
    EXPECT_EQ(error_code(refresh(*transaction, 1, kNow)), "");
  }
  EXPECT_TRUE(expirations(1).access == kNow);
}

TEST_F(AuthDatabaseTest, RefreshUsesExpirationChangedWhileWaiting) {
  insert_user(1, kFar, kFar);
  const auto holder = connection_->begin();
  ASSERT_TRUE(lock_user(*holder, 1));
  holder->execute("UPDATE users SET refresh_token_expires_at = $1 WHERE id = 1",
                  {kNow});

  std::string code;
  EXPECT_TRUE(blocks_until(
      [&](db::Transaction& transaction) {
        code = error_code(refresh(transaction, 1, kNow));
      },
      [&] { holder->commit(); }));

  EXPECT_EQ(code, "refresh_token_expired");
  EXPECT_TRUE(expirations(1).access == kFar);
}

TEST_F(AuthDatabaseTest, LockUserWaitsForSameUserOnly) {
  insert_user(1, kFar, kFar);
  insert_user(2, kFar, kFar);
  const auto holder = connection_->begin();
  ASSERT_TRUE(lock_user(*holder, 1));
  {
    // 待たされると、lock_timeout で Error になる
    const auto other = connect();
    const auto transaction = other->begin();
    EXPECT_TRUE(lock_user(*transaction, 2));
  }

  std::optional<bool> locked;
  EXPECT_TRUE(blocks_until(
      [&](db::Transaction& transaction) { locked = lock_user(transaction, 1); },
      [&] { holder->commit(); }));
  EXPECT_EQ(locked, true);
}

TEST_F(AuthDatabaseTest, LockUserReportsUnknownUser) {
  const auto transaction = connection_->begin();
  EXPECT_FALSE(lock_user(*transaction, 1));
}

TEST_F(AuthDatabaseTest, AuthenticationDoesNotWaitForLock) {
  insert_user(1, kFar, kFar);
  const auto other = connect();
  const auto holder = other->begin();
  ASSERT_TRUE(lock_user(*holder, 1));
  // 待たされると、lock_timeout で Error になる
  EXPECT_EQ(error_code(authenticate_with("Bearer user-1", kNow)), "");
}

}  // namespace
}  // namespace ghost::auth
