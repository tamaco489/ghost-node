#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <string>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

using MasterItem = ScenarioTest;

const std::string kItems = "/v1/master/items/";

TEST_F(MasterItem, ReturnsItem) {
  const HttpResponse response = load_client().get(kItems + "1001");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_EQ(response.json(), nlohmann::json({{"id", 1001},
                                             {"name", "鉄の剣"},
                                             {"category", "weapon"},
                                             {"rarity", 3},
                                             {"max_stack", 1},
                                             {"stamina_recovery", nullptr}}));
}

TEST_F(MasterItem, ReturnsStaminaRecoveryOfConsumable) {
  const HttpResponse response = load_client().get(kItems + "4001");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.json(), nlohmann::json({{"id", 4001},
                                             {"name", "体力の水薬 (小)"},
                                             {"category", "consumable"},
                                             {"rarity", 1},
                                             {"max_stack", 99},
                                             {"stamina_recovery", 10}}));
}

TEST_F(MasterItem, RejectsInvalidId) {
  HttpClient client = load_client();
  for (const std::string id :
       {"0", "-1", "%2B1001", "01001", "%201001", "1001%20", "abc", "1001a",
        "1001.0", "9223372036854775808", "100000000000000000000000000000"}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(is_error(client.get(kItems + id), 400, "invalid_parameter"));
  }
  // 接続は閉じない
  EXPECT_EQ(client.get(kItems + "1001").new_connections, 0);
}

TEST_F(MasterItem, ReportsUnknownId) {
  HttpClient client = load_client();
  const HttpResponse response = client.get(kItems + "99999");
  EXPECT_TRUE(is_error(response, 404, "item_not_found"));
  EXPECT_EQ(response.json()["error"]["message"], "item 99999 was not found");
  EXPECT_TRUE(is_error(client.get(kItems + "9223372036854775807"), 404,
                       "item_not_found"));
}

}  // namespace
}  // namespace ghost::scenario
