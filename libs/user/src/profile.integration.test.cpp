#include "ghost/user/profile.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"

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

class ProfileDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override { run("TRUNCATE users", {}); }

  // 1 つの SQL だけのトランザクションを確定する。
  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  void insert_user(std::int64_t id, const std::string& name, std::int32_t level,
                   db::Timestamp created_at, db::Timestamp expires_at) {
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES ($1, $2, $3, $4, $5, $5)",
        {id, name, level, created_at, expires_at});
  }

  // 処理を最後まで進めた応答を返す。遅延は注入しない。
  http::Response get(const std::optional<std::string>& authorization) {
    auto exchange = std::make_shared<server::Exchange>();
    if (authorization) {
      exchange->request.headers = {{"Authorization", *authorization}};
    }
    const server::Step first = profile_handler(clock_)(exchange);
    server::Step last =
        std::get<server::Offload>(first.action).work(*connection_)();
    if (const auto* wait = std::get_if<server::Wait>(&last.action)) {
      last = wait->next();
    }
    return std::get<http::Response>(last.action);
  }

  const FixedClock clock_;
  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(ProfileDatabaseTest, ReturnsProfileOfTokenUser) {
  insert_user(1, "ほか", 2, kNow, kNow + 1ms);
  // ミリ秒より下は切り捨てる
  insert_user(
      9'000'000'000, "勇者 \"A\"", 42,
      std::chrono::sys_days{2025y / 12 / 31} + 23h + 59min + 59s + 999'999us,
      kNow + 1ms);

  const http::Response response = get("Bearer user-9000000000");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"id", 9'000'000'000},
                            {"name", "勇者 \"A\""},
                            {"level", 42},
                            {"created_at", "2025-12-31T23:59:59.999Z"}}));
}

TEST_F(ProfileDatabaseTest, RejectsUnauthenticatedRequest) {
  insert_user(1, "test", 1, kNow, kNow);
  const auto code = [this](const std::optional<std::string>& authorization) {
    const http::Response response = get(authorization);
    EXPECT_EQ(response.status, 401);
    return nlohmann::json::parse(response.body)["error"]["code"]
        .get<std::string>();
  };
  EXPECT_EQ(code(std::nullopt), "unauthorized");
  EXPECT_EQ(code("Bearer user-2"), "unauthorized");
  EXPECT_EQ(code("Bearer user-1"), "token_expired");
}

}  // namespace
}  // namespace ghost::user
