#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr std::int64_t kUser = 61;
constexpr std::int64_t kDelayedUser = 62;
static_assert(kTokenRefreshUsers.first <= kUser &&
              kDelayedUser <= kTokenRefreshUsers.last);

// リフレッシュトークンの期限も切らせて生成したユーザー。だれが切れるかは、生成の
// たびに同じになる。更新は失敗し、何も変えない
constexpr std::int64_t kBothTokensExpired = 1021;

HttpRequest refresh_request(const std::string& body) {
  return {.method = "POST",
          .path = "/v1/auth/token/refresh",
          .headers = {{"Content-Type", "application/json"}},
          .body = body};
}

std::string body_with(const std::string& refresh_token) {
  return nlohmann::json({{"refresh_token", refresh_token}}).dump();
}

std::string body_of(std::int64_t user_id) {
  return body_with("refresh-" + std::to_string(user_id));
}

HttpRequest profile_request(std::int64_t user_id) {
  return {
      .path = "/v1/users/me",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}}};
}

// 時刻と遅延はサーバー全体に効くので、テストが途中で失敗しても、TearDown
// で既定に 戻す。
class TokenRefresh : public ::testing::Test {
 protected:
  void TearDown() override {
    // 1 つの送信が失敗しても、残りを戻す
    for (const auto& [path, body] :
         std::vector<std::pair<std::string, std::string>>{
             {"/admin/latency", latency_body(0)},
             {"/admin/clock", R"({"mode":"real"})"}}) {
      SCOPED_TRACE(path);
      try {
        EXPECT_EQ(put_admin(path, body).status, 200);
      } catch (const TransportError& error) {
        ADD_FAILURE() << error.what();
      }
    }
  }

  static std::string latency_body(int delay_ms) {
    return nlohmann::json({{"endpoint", "POST /v1/auth/token/refresh"},
                           {"min_ms", delay_ms},
                           {"max_ms", delay_ms}})
        .dump();
  }

  HttpResponse put_admin(const std::string& path, const std::string& body) {
    return admin_.send({.method = "PUT",
                        .path = path,
                        .headers = {{"Content-Type", "application/json"}},
                        .body = body});
  }

  void stop_clock_at(const std::string& now) {
    const HttpResponse response =
        put_admin("/admin/clock",
                  nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
};

TEST_F(TokenRefresh, ExtendsExpirationTo24HoursFromNow) {
  ASSERT_NO_FATAL_FAILURE(stop_clock_at("2030-01-02T03:04:05.678Z"));
  const HttpResponse first = load_.send(refresh_request(body_of(kUser)));
  ASSERT_EQ(first.status, 200) << first.body;
  EXPECT_EQ(first.header("content-type"), "application/json");
  EXPECT_EQ(first.json(),
            nlohmann::json({{"access_token", "user-61"},
                            {"expires_at", "2030-01-03T03:04:05.678Z"}}));

  // 応答の期限と、DB の期限が、ミリ秒まで同じ
  ASSERT_NO_FATAL_FAILURE(stop_clock_at("2030-01-03T03:04:05.677Z"));
  EXPECT_EQ(load_.send(profile_request(kUser)).status, 200);
  ASSERT_NO_FATAL_FAILURE(stop_clock_at("2030-01-03T03:04:05.678Z"));
  EXPECT_TRUE(
      is_error(load_.send(profile_request(kUser)), 401, "token_expired"));

  // アクセストークンだけが切れたユーザーは、更新すると、また使える
  EXPECT_EQ(load_.send(refresh_request(body_of(kUser))).status, 200);
  EXPECT_EQ(load_.send(profile_request(kUser)).status, 200);

  const HttpResponse advanced =
      put_admin("/admin/clock", R"({"mode":"offset","advance_seconds":86400})");
  ASSERT_EQ(advanced.status, 200) << advanced.body;
  EXPECT_TRUE(
      is_error(load_.send(profile_request(kUser)), 401, "token_expired"));
}

TEST_F(TokenRefresh, IgnoresUnknownFields) {
  const HttpResponse response = load_.send(
      refresh_request(R"({"refresh_token":"refresh-61","unknown":[1]})"));
  EXPECT_EQ(response.status, 200) << response.body;
}

TEST_F(TokenRefresh, RejectsInvalidBody) {
  for (const std::string body :
       {"", "refresh-61", R"(["refresh-61"])", "{}",
        R"({"refresh_token":null})", R"({"refresh_token":61})"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(
        is_error(load_.send(refresh_request(body)), 400, "invalid_parameter"));
  }
  // 接続は閉じない
  EXPECT_EQ(load_.send(refresh_request("{}")).new_connections, 0);
}

TEST_F(TokenRefresh, RejectsInvalidToken) {
  const auto expect_unauthorized = [](const HttpResponse& response,
                                      const std::string& code) {
    EXPECT_TRUE(is_error(response, 401, code));
    EXPECT_EQ(response.header("www-authenticate"), "Bearer");
  };
  // 最後は、いないユーザー
  for (const std::string token : {"", "refresh-", "refresh-061", "refresh-abc",
                                  "user-61", "refresh-9223372036854775807"}) {
    SCOPED_TRACE(token);
    expect_unauthorized(load_.send(refresh_request(body_with(token))),
                        "unauthorized");
  }
  expect_unauthorized(load_.send(refresh_request(body_of(kBothTokensExpired))),
                      "refresh_token_expired");
}

TEST_F(TokenRefresh, DelaysOnlyResponsesDecidedByDatabase) {
  constexpr milliseconds kDelay{1000};
  const HttpResponse changed = put_admin("/admin/latency", latency_body(1000));
  ASSERT_EQ(changed.status, 200) << changed.body;

  struct Case {
    std::string body;
    int status;
    bool delayed;
  };
  for (const auto& [body, status, delayed] :
       {Case{.body = body_of(kDelayedUser), .status = 200, .delayed = true},
        Case{.body = body_of(kBothTokensExpired),
             .status = 401,
             .delayed = true},
        // いないユーザー
        Case{.body = body_with("refresh-9223372036854775807"),
             .status = 401,
             .delayed = true},
        Case{.body = body_with("refresh-061"), .status = 401, .delayed = false},
        Case{.body = "{}", .status = 400, .delayed = false}}) {
    SCOPED_TRACE(body);
    const auto start = steady_clock::now();
    const HttpResponse response = load_.send(refresh_request(body));
    const auto elapsed = steady_clock::now() - start;
    EXPECT_EQ(response.status, status);
    if (delayed) {
      EXPECT_GE(elapsed, kDelay);
    } else {
      EXPECT_LT(elapsed, kDelay);
    }
  }
}

}  // namespace
}  // namespace ghost::scenario
