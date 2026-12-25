#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/user/stamina_handler.hpp"
#include "ghost/user/stamina_store.hpp"

namespace ghost::user {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};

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

class StaminaDatabaseTest : public ::testing::Test {
 protected:
  // ユーザー 1 と 2 を入れる。2 の期限は切れている
  void SetUp() override {
    run("TRUNCATE users, staminas", {});
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES (1, 'a', 1, $1, $2, $2), (2, 'b', 1, $1, $1, $2)",
        {kNow, kNow + 1ms});
  }

  // 1 つの SQL だけのトランザクションを確定する。
  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  // ワーカーの処理を終えた次の 1 歩を返す。
  server::Step send(std::int64_t user_id) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(user_id)}};
    const server::Step first = stamina_handler(clock_)(exchange);
    return std::get<server::Offload>(first.action).work(*connection_)();
  }

  // 200 の応答の本文。遅延を待ってから返すことも確かめる。
  nlohmann::json get(std::int64_t user_id) {
    const server::Step delayed = send(user_id);
    const server::Step last = std::get<server::Wait>(delayed.action).next();
    const auto& response = std::get<http::Response>(last.action);
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(response.content_type, "application/json");
    return nlohmann::json::parse(response.body);
  }

  const FixedClock clock_;
  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(StaminaDatabaseTest, ReturnsRecoveredStaminaOfTokenUser) {
  run("UPDATE users SET access_token_expires_at = $1", {kNow + 1ms});
  run("INSERT INTO staminas (user_id, current, updated_at) "
      "VALUES (1, 10, $1), (2, 20, $2)",
      {kNow - 450s, kNow - 299s});
  EXPECT_EQ(get(1),
            nlohmann::json({{"current", 11},
                            {"max", 100},
                            {"recover_interval_seconds", 300},
                            {"next_recover_at", "2026-01-02T00:02:30.000Z"}}));
  EXPECT_EQ(get(2),
            nlohmann::json({{"current", 20},
                            {"max", 100},
                            {"recover_interval_seconds", 300},
                            {"next_recover_at", "2026-01-02T00:00:01.000Z"}}));
}

TEST_F(StaminaDatabaseTest, ReturnsNullNextRecoveryAtMaxOrMore) {
  run("INSERT INTO staminas (user_id, current, updated_at) VALUES (1, 0, $1)",
      {kNow - 300s});
  for (const std::int32_t current : {100, 1'000'000'000}) {
    SCOPED_TRACE(current);
    run("UPDATE staminas SET current = $1", {current});
    EXPECT_EQ(get(1), nlohmann::json({{"current", current},
                                      {"max", 100},
                                      {"recover_interval_seconds", 300},
                                      {"next_recover_at", nullptr}}));
  }
}

TEST_F(StaminaDatabaseTest, RejectsExpiredTokenWithoutDelay) {
  const server::Step step = send(2);
  const auto& response = std::get<http::Response>(step.action);
  EXPECT_EQ(response.status, 401);
  EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"],
            "token_expired");
}

TEST_F(StaminaDatabaseTest, FailsWithoutRow) {
  EXPECT_THROW(send(1), std::runtime_error);
  const auto transaction = connection_->begin();
  EXPECT_THROW(
      write_stamina(*transaction, 1, {.current = 1, .updated_at = kNow}),
      std::runtime_error);
}

}  // namespace
}  // namespace ghost::user
