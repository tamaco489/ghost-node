#include "ghost/admin/token_list_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <variant>

#include "ghost/sim/adjustable_clock.hpp"
#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{
    std::chrono::year{2026} / std::chrono::January / 1};

class TokenListHandlerTest : public ::testing::Test {
 protected:
  TokenListHandlerTest() { clock_.set_fixed(kNow); }

  server::Step first_step(const std::string& query) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.query = query;
    return token_list_handler(clock_)(exchange);
  }

  void expect_rejected(const std::string& query) {
    SCOPED_TRACE(query);
    const server::Step step = first_step(query);
    // DB を使わずに返す
    const auto* response = std::get_if<http::Response>(&step.action);
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->status, 400);
    EXPECT_EQ(error_code(*response), "invalid_parameter");
  }

  sim::SystemClock system_clock_;
  sim::AdjustableClock clock_{system_clock_};
};

TEST_F(TokenListHandlerTest, RejectsInvalidQuery) {
  for (const std::string query :
       {"status=other", "status=", "status=VALID", "status=valid&status=all",
        "page=0", "page=-1", "page=a", "page=", "page_size=0",
        "page_size=10001", "page_size=1&page_size=2",
        "page=99999999999999999999"}) {
    ASSERT_NO_FATAL_FAILURE(expect_rejected(query));
  }
}

TEST_F(TokenListHandlerTest, ReturnsPageOfTokens) {
  const db::Timestamp access = std::chrono::sys_days{
      std::chrono::year{2026} / std::chrono::January / 2};
  const db::Timestamp refresh = std::chrono::sys_days{
      std::chrono::year{2027} / std::chrono::January / 1};
  FakeConnection connection([&](const std::string& sql) {
    if (sql.starts_with("SELECT count")) {
      return db::Result{.rows = {{std::int64_t{5}}}};
    }
    return db::Result{.rows = {{std::int64_t{3}, access, refresh}}};
  });
  const http::Response response =
      run_to_end(first_step("status=valid&page=2&page_size=2"), connection);
  ASSERT_EQ(response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json::parse(R"({
    "data": [{
      "user_id": 3,
      "access_token": "user-3",
      "access_token_expires_at": "2026-01-02T00:00:00.000Z",
      "refresh_token": "refresh-3",
      "refresh_token_expires_at": "2027-01-01T00:00:00.000Z"
    }],
    "pagination": {"page": 2, "page_size": 2, "total_count": 5}
  })"));
  ASSERT_EQ(connection.statements.size(), 3U);
  EXPECT_NE(connection.statements.at(1).find("ORDER BY id"),
            std::string::npos);
  EXPECT_EQ(connection.statements.at(2), "COMMIT");
}

TEST_F(TokenListHandlerTest, ReturnsEmptyDataBeyondLastPage) {
  FakeConnection connection([](const std::string& sql) {
    if (sql.starts_with("SELECT count")) {
      return db::Result{.rows = {{std::int64_t{5}}}};
    }
    return db::Result{};
  });
  // 位置が 64 ビットの整数を超えるページは、読まずに空で返す
  const http::Response response = run_to_end(
      first_step("page=9223372036854775807&page_size=10000"), connection);
  ASSERT_EQ(response.status, 200);
  const auto body = nlohmann::json::parse(response.body);
  EXPECT_TRUE(body.at("data").empty());
  EXPECT_EQ(body.at("pagination").at("total_count"), 5);
  EXPECT_EQ(connection.statements.size(), 2U);
}

}  // namespace
}  // namespace ghost::admin
