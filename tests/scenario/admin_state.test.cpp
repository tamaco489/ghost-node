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

constexpr std::int64_t kUser = 81;
static_assert(kAdminStateUsers.first <= kUser &&
              kUser <= kAdminStateUsers.last);

const std::string kUserPath = "/admin/users/" + std::to_string(kUser);
const std::string kItemPath = "/admin/limited-items/1";

// db/master/limited_items.csv の 1 の値
const nlohmann::json kInitialItem = {
    {"id", 1},
    {"item_id", 1100},
    {"price_paid_gems", 3000},
    {"stock_total", 100},
    {"reserved_count", 0},
    {"sold_count", 0},
    {"remaining", 100},
    {"sale_starts_at", "2000-01-01T00:00:00.000Z"},
    {"sale_ends_at", "2099-12-31T23:59:59.000Z"},
    {"my_status", "none"}};

class AdminState : public ScenarioTest {
 protected:
  HttpResponse reset(const std::string& body) {
    return admin_.send({.method = "POST",
                        .path = "/admin/reset",
                        .headers = {{"Content-Type", "application/json"}},
                        .body = body});
  }

  // 何も変えずに読む、限定アイテム 1 の今の値
  nlohmann::json item() { return put(admin_, kItemPath, "{}").json(); }

  // 今の時刻。止まっていれば、その時刻から動き始める
  std::string now() {
    return put(admin_, "/admin/clock",
               R"({"mode":"offset","advance_seconds":0})")
        .json()["now"];
  }

  static HttpResponse profile() {
    return load_client().send(
        {.path = "/v1/users/me",
         .headers = {
             {"Authorization", "Bearer user-" + std::to_string(kUser)}}});
  }

  HttpClient admin_ = admin_client();
};

TEST_F(AdminState, ChangesLimitedItemAndResetsIt) {
  EXPECT_EQ(item(), kInitialItem);

  const HttpResponse changed =
      put(admin_, kItemPath,
          R"({"stock_total":7,"price_paid_gems":1,)"
          R"("sale_starts_at":"2030-01-02T09:00:00+09:00",)"
          R"("sale_ends_at":"2030-01-03T00:00:00Z","clear_records":true})");
  EXPECT_EQ(changed.status, 200);
  EXPECT_EQ(changed.header("content-type"), "application/json");
  auto expected = kInitialItem;
  expected.update({{"stock_total", 7},
                   {"remaining", 7},
                   {"price_paid_gems", 1},
                   {"sale_starts_at", "2030-01-02T00:00:00.000Z"},
                   {"sale_ends_at", "2030-01-03T00:00:00.000Z"}});
  EXPECT_EQ(changed.json(), expected);
  EXPECT_EQ(item(), expected);

  const HttpResponse response = reset(R"({"targets":["limited_items"]})");
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(response.body, "");
  EXPECT_EQ(item(), kInitialItem);
}

TEST_F(AdminState, RejectsInvalidLimitedItemWithoutChange) {
  for (const std::string body :
       {"", R"({"stock_total":1000000001})", R"({"stock_total":1,"x":1})",
        R"({"stock_total":1,"sale_ends_at":"2000-01-01T00:00:00Z"})"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(
        is_error(put(admin_, kItemPath, body), 400, "invalid_parameter"));
  }
  EXPECT_TRUE(is_error(put(admin_, "/admin/limited-items/0", "{}"), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(is_error(put(admin_, "/admin/limited-items/99999", "{}"), 404,
                       "limited_item_not_found"));
  EXPECT_EQ(item(), kInitialItem);
}

TEST_F(AdminState, ExpiresTokenOfUser) {
  nlohmann::json expected = put(admin_, kUserPath, "{}").json();
  expected.update({{"user_id", kUser},
                   {"access_token_expires_at", "2020-01-01T00:00:00.000Z"},
                   {"refresh_token_expires_at", "2099-12-31T23:59:59.000Z"}});
  const HttpResponse expired =
      put(admin_, kUserPath,
          R"({"access_token_expires_at":"2020-01-01T00:00:00Z",)"
          R"("refresh_token_expires_at":"2099-12-31T23:59:59Z"})");
  EXPECT_EQ(expired.status, 200);
  EXPECT_EQ(expired.json(), expected);
  EXPECT_TRUE(is_error(profile(), 401, "token_expired"));

  EXPECT_EQ(put(admin_, kUserPath,
                R"({"access_token_expires_at":"2099-12-31T23:59:59Z"})")
                .status,
            200);
  EXPECT_EQ(profile().status, 200);
}

TEST_F(AdminState, RejectsInvalidUser) {
  for (const std::string body :
       {"", R"({"access_token_expires_at":"2020-01-01"})",
        R"({"access_token_expires_at":"2020-01-01T00:00:00Z","unknown":{}})"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(
        is_error(put(admin_, kUserPath, body), 400, "invalid_parameter"));
  }
  EXPECT_TRUE(
      is_error(put(admin_, "/admin/users/0", "{}"), 400, "invalid_parameter"));
  EXPECT_TRUE(is_error(put(admin_, "/admin/users/9223372036854775807", "{}"),
                       404, "user_not_found"));
}

TEST_F(AdminState, AcceptsIdempotencyTarget) {
  ASSERT_EQ(put(admin_, kItemPath, R"({"stock_total":7})").status, 200);
  EXPECT_EQ(reset(R"({"targets":["idempotency"]})").status, 204);
  EXPECT_EQ(item()["stock_total"], 7);
}

TEST_F(AdminState, ResetsEverythingWithoutBody) {
  ASSERT_EQ(put(admin_, kItemPath, R"({"stock_total":7})").status, 200);
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2090-01-01T00:00:00Z"})")
                .status,
            200);
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"GET /v1/health","min_ms":0,"max_ms":0,)"
                R"("reset_rate":1})")
                .status,
            200);
  EXPECT_EQ(reset("").status, 204);
  EXPECT_EQ(item(), kInitialItem);
  EXPECT_LT(now(), "2090");
  EXPECT_EQ(load_client().get("/v1/health").status, 200);
}

TEST_F(AdminState, UnknownTargetResetsNothing) {
  ASSERT_EQ(put(admin_, kItemPath, R"({"stock_total":7})").status, 200);
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2090-01-01T00:00:00Z"})")
                .status,
            200);
  for (const std::string target : {"none", "Clock", "limited_item"}) {
    SCOPED_TRACE(target);
    EXPECT_TRUE(is_error(
        reset(R"({"targets":["limited_items","clock",")" + target + R"("]})"),
        400, "invalid_parameter"));
  }
  EXPECT_EQ(item()["stock_total"], 7);
  EXPECT_TRUE(now().starts_with("2090-01-01"));
}

TEST_F(AdminState, IsNotAvailableOnLoadPort) {
  HttpClient load = load_client();
  for (const std::string& path : {kItemPath, kUserPath}) {
    SCOPED_TRACE(path);
    EXPECT_TRUE(is_error(put(load, path, "{}"), 404, "route_not_found"));
  }
  EXPECT_TRUE(is_error(load.send({.method = "POST", .path = "/admin/reset"}),
                       404, "route_not_found"));
}

}  // namespace
}  // namespace ghost::scenario
