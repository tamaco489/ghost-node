#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include "support/http_client.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

using Health = ScenarioTest;

TEST_F(Health, ReturnsOk) {
  const HttpResponse response = load_client().get("/v1/health");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_EQ(response.json(), nlohmann::json({{"status", "ok"}}));
}

}  // namespace
}  // namespace ghost::scenario
