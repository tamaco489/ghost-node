#include "ghost/user/profile.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/test_support/clock.hpp"
#include "ghost/test_support/database.hpp"

namespace ghost::user {
namespace {

using namespace std::chrono_literals;
using test_support::connect;
using test_support::run;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};

class ProfileDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override { run(*connection_, "TRUNCATE users"); }

  void insert_user(std::int64_t id, const std::string& name, std::int32_t level,
                   db::Timestamp created_at, db::Timestamp expires_at) {
    run(*connection_,
        "INSERT INTO users (id, name, level, created_at, "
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

  const test_support::FixedClock clock_{kNow};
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
