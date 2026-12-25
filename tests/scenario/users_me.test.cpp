#include <gtest/gtest.h>

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using UsersMe = ScenarioTest;

constexpr std::int64_t kUser = 123;
static_assert(kUsersMeUsers.first <= kUser && kUser <= kUsersMeUsers.last);

// 期限を切らせて生成したユーザー。だれが切れるかは、生成のたびに同じになる。
// 変わったら、db/generated/users.sql で、期限が 2026-12-01 の人を探す
constexpr std::int64_t kAccessTokenExpired = 1011;
constexpr std::int64_t kBothTokensExpired = 1021;

HttpRequest request_with(const std::string& authorization) {
  return {.path = "/v1/users/me",
          .headers = {{"Authorization", authorization}}};
}

HttpRequest request_of(std::int64_t user_id) {
  return request_with("Bearer user-" + std::to_string(user_id));
}

TEST_F(UsersMe, ReturnsProfileOfTokenUser) {
  const HttpResponse response = load_client().send(request_of(kUser));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_EQ(response.json(),
            nlohmann::json({{"id", kUser},
                            {"name", "player00123"},
                            {"level", 42},
                            {"created_at", "2026-09-03T05:26:45.000Z"}}));
}

TEST_F(UsersMe, RejectsMissingOrInvalidToken) {
  HttpClient client = load_client();
  const auto expect_unauthorized = [](const HttpResponse& response) {
    EXPECT_TRUE(is_error(response, 401, "unauthorized"));
    EXPECT_EQ(response.header("www-authenticate"), "Bearer");
  };
  expect_unauthorized(client.get("/v1/users/me"));
  // 最後は、いないユーザー
  for (const std::string authorization :
       {"user-123", "Basic user-123", "Bearer user-0123", "Bearer user-abc",
        "Bearer refresh-123", "Bearer user-9223372036854775807"}) {
    SCOPED_TRACE(authorization);
    expect_unauthorized(client.send(request_with(authorization)));
  }
  // 接続は閉じない
  EXPECT_EQ(client.send(request_of(kUser)).new_connections, 0);
}

TEST_F(UsersMe, RejectsExpiredToken) {
  HttpClient client = load_client();
  for (const std::int64_t user_id : {kAccessTokenExpired, kBothTokensExpired}) {
    SCOPED_TRACE(user_id);
    const HttpResponse response = client.send(request_of(user_id));
    EXPECT_TRUE(is_error(response, 401, "token_expired"));
    EXPECT_EQ(response.header("www-authenticate"), "Bearer");
  }
}

}  // namespace
}  // namespace ghost::scenario
