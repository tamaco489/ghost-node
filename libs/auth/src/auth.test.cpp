#include "ghost/auth/auth.hpp"

#include <gtest/gtest.h>

#include <string>
#include <variant>
#include <vector>

#include "ghost/db/error.hpp"

namespace ghost::auth {
namespace {

constexpr sim::Clock::TimePoint kNow{};

// どの SQL も失敗する。
class FailingTransaction final : public db::Transaction {
 public:
  db::Result execute(const std::string& /*sql*/,
                     const std::vector<db::Value>& /*params*/) override {
    ++executed;
    throw db::Error("failed", "55P03", false);
  }
  void commit() override { ADD_FAILURE() << "確定してはいけない"; }

  int executed = 0;
};

void expect_unauthorized(const http::Error& error) {
  EXPECT_EQ(error.status, 401);
  EXPECT_EQ(error.code, "unauthorized");
  EXPECT_EQ(error.message, "token is missing or invalid");
  ASSERT_EQ(error.headers.size(), 1);
  EXPECT_EQ(error.headers.at(0).name, "WWW-Authenticate");
  EXPECT_EQ(error.headers.at(0).value, "Bearer");
}

TEST(AuthTest, RejectsMalformedTokenWithoutReadingDatabase) {
  FailingTransaction transaction;
  const auto missing = authenticate(transaction, nullptr, kNow);
  ASSERT_TRUE(std::holds_alternative<http::Error>(missing));
  ASSERT_NO_FATAL_FAILURE(expect_unauthorized(std::get<http::Error>(missing)));

  const std::string authorization = "Bearer user-01";
  const auto malformed = authenticate(transaction, &authorization, kNow);
  ASSERT_TRUE(std::holds_alternative<http::Error>(malformed));
  ASSERT_NO_FATAL_FAILURE(
      expect_unauthorized(std::get<http::Error>(malformed)));

  const auto refreshed = refresh(transaction, "refresh-01", kNow);
  ASSERT_TRUE(std::holds_alternative<http::Error>(refreshed));
  ASSERT_NO_FATAL_FAILURE(
      expect_unauthorized(std::get<http::Error>(refreshed)));

  EXPECT_EQ(transaction.executed, 0);
}

TEST(AuthTest, PassesDatabaseErrorThrough) {
  FailingTransaction transaction;
  const std::string authorization = "Bearer user-1";
  EXPECT_THROW((void)authenticate(transaction, &authorization, kNow),
               db::Error);
  EXPECT_THROW((void)refresh(transaction, "refresh-1", kNow), db::Error);
  EXPECT_THROW((void)lock_user(transaction, 1), db::Error);
  EXPECT_EQ(transaction.executed, 3);
}

}  // namespace
}  // namespace ghost::auth
