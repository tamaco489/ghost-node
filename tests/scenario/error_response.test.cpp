#include "support/error_response.hpp"

#include <gtest/gtest.h>

#include "support/http_client.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

using ErrorResponse = ScenarioTest;

TEST_F(ErrorResponse, UnknownPathIsNotFoundOnLoadPort) {
  EXPECT_TRUE(is_error(load_client().get("/none"), 404, "route_not_found"));
}

TEST_F(ErrorResponse, UnknownPathIsNotFoundOnAdminPort) {
  EXPECT_TRUE(is_error(admin_client().get("/none"), 404, "route_not_found"));
}

// 本文を読み飛ばさないと、同じ接続の次のリクエストがずれる
TEST_F(ErrorResponse, WrongMethodKeepsConnectionUsable) {
  HttpClient client = load_client();
  const HttpResponse response =
      client.send({.method = "POST",
                   .path = "/v1/health",
                   .headers = {{"Content-Type", "application/json"}},
                   .body = R"({"key":"value"})"});
  EXPECT_TRUE(is_error(response, 405, "method_not_allowed"));
  EXPECT_EQ(response.header("allow"), "GET");

  const HttpResponse next = client.get("/v1/health");
  EXPECT_EQ(next.status, 200);
  // libcurl は、接続が切れていれば開き直すので、ステータスだけでは分からない
  EXPECT_EQ(next.new_connections, 0);
}

}  // namespace
}  // namespace ghost::scenario
