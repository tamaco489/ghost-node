#include "ghost/admin/user_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <variant>

#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

server::Step first_step(const std::string& id, const std::string& body) {
  return change_user(make_exchange(body, {{"user_id", id}}));
}

void expect_rejected(const std::string& id, const std::string& body) {
  SCOPED_TRACE(id + " " + body);
  const server::Step step = first_step(id, body);
  // DB を使わずに返す
  const auto* response = std::get_if<http::Response>(&step.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, 400);
  EXPECT_EQ(error_code(*response), "invalid_parameter");
}

TEST(UserHandler, RejectsInvalidRequest) {
  for (const std::string id : {"0", "-1", "01", "a", "9223372036854775808"}) {
    ASSERT_NO_FATAL_FAILURE(expect_rejected(id, "{}"));
  }
  for (const std::string body :
       {"", "[]", R"({"access_token_expires_at":null})",
        R"({"access_token_expires_at":1})",
        R"({"access_token_expires_at":"2026-01-01T00:00:00"})",
        R"({"access_token_expires_at":"1969-12-31T23:59:59.999Z"})",
        R"({"refresh_token_expires_at":"9000-01-01T00:00:00Z"})",
        // まだ作っていない項目
        R"({"wallet":{"coins":1}})", R"({"user_id":1})"}) {
    ASSERT_NO_FATAL_FAILURE(expect_rejected("1", body));
  }
}

TEST(UserHandler, LocksUserBeforeChange) {
  FakeConnection connection([](const std::string& /*sql*/) {
    const db::Timestamp time = std::chrono::sys_days{std::chrono::year{2026} /
                                                     std::chrono::January / 1};
    return db::Result{.rows = {{time, time}}};
  });
  const http::Response changed = run_to_end(
      first_step("1", R"({"access_token_expires_at":"2026-01-01T00:00:00Z"})"),
      connection);
  EXPECT_EQ(changed.status, 200);
  ASSERT_EQ(connection.statements.size(), 4U);
  EXPECT_TRUE(connection.statements.at(0).ends_with("FOR UPDATE"));
  EXPECT_TRUE(connection.statements.at(1).starts_with("UPDATE users"));
  EXPECT_EQ(connection.statements.at(3), "COMMIT");

  // 変える項目がなければ、書き込まない
  connection.statements.clear();
  EXPECT_EQ(run_to_end(first_step("1", "{}"), connection).status, 200);
  for (const std::string& sql : connection.statements) {
    EXPECT_FALSE(sql.starts_with("UPDATE")) << sql;
  }
}

}  // namespace
}  // namespace ghost::admin
