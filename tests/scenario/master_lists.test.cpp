#include <gtest/gtest.h>

#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>

#include "support/http_client.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

using MasterVersionScenario = ScenarioTest;
using MasterItemsScenario = ScenarioTest;
using MasterQuestsScenario = ScenarioTest;

constexpr std::size_t kVersionLength = 12;

std::string current_etag(HttpClient& client) {
  const HttpResponse response = client.get("/v1/master/version");
  return "\"" + response.json().at("version").get<std::string>() + "\"";
}

HttpRequest items_request(const std::string& if_none_match) {
  return {.path = "/v1/master/items",
          .headers = {{"If-None-Match", if_none_match}}};
}

TEST_F(MasterVersionScenario, ReturnsVersionAndUpdatedAt) {
  const HttpResponse response = load_client().get("/v1/master/version");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  const nlohmann::json body = response.json();
  EXPECT_EQ(body.at("version").get<std::string>().size(), kVersionLength);
  // 例: 2026-12-24T04:00:00.000Z
  const std::string updated_at = body.at("updated_at").get<std::string>();
  ASSERT_EQ(updated_at.size(), 24U);
  EXPECT_EQ(updated_at.back(), 'Z');
  EXPECT_EQ(updated_at[10], 'T');
}

TEST_F(MasterItemsScenario, ReturnsAllItemsInAscendingIdOrder) {
  HttpClient client = load_client();
  const HttpResponse response = client.get("/v1/master/items");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_EQ(response.header("etag"), current_etag(client));
  const nlohmann::json body = response.json();
  const nlohmann::json& data = body.at("data");
  ASSERT_GT(data.size(), 1U);
  for (std::size_t i = 1; i < data.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_LT(data.at(i - 1).at("id").get<long long>(),
              data.at(i).at("id").get<long long>());
  }
  // 1 件の形は、アイテムを 1 件返す API と同じ
  for (const nlohmann::json& item : data) {
    if (item.at("id") == 1001 || item.at("id") == 4001) {
      EXPECT_EQ(item, client
                          .get("/v1/master/items/" +
                               std::to_string(item.at("id").get<long long>()))
                          .json());
    }
  }
}

TEST_F(MasterItemsScenario, ReturnsNotModifiedWhenEtagMatches) {
  HttpClient client = load_client();
  const std::string etag = current_etag(client);
  for (const std::string& condition :
       {etag, "W/" + etag, "\"other\", " + etag, std::string("*")}) {
    SCOPED_TRACE(condition);
    const HttpResponse response = client.send(items_request(condition));
    EXPECT_EQ(response.status, 304);
    EXPECT_TRUE(response.body.empty());
    EXPECT_EQ(response.header("etag"), etag);
  }
}

TEST_F(MasterItemsScenario, ReturnsBodyWhenEtagDiffers) {
  HttpClient client = load_client();
  const HttpResponse response = client.send(items_request("\"other\""));
  EXPECT_EQ(response.status, 200);
  EXPECT_FALSE(response.body.empty());
  EXPECT_EQ(response.header("etag"), current_etag(client));
}

TEST_F(MasterQuestsScenario, ReturnsQuestsWithDrops) {
  const HttpResponse response = load_client().get("/v1/master/quests");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_FALSE(response.header("etag").has_value());
  const nlohmann::json body = response.json();
  const nlohmann::json& data = body.at("data");
  ASSERT_GT(data.size(), 1U);
  EXPECT_EQ(data.at(0), nlohmann::json({{"id", 10},
                                        {"name", "はじまりの森"},
                                        {"stamina_cost", 10},
                                        {"drops",
                                         {{{"item_id", 3001},
                                           {"probability", 0.8},
                                           {"min_quantity", 1},
                                           {"max_quantity", 3}},
                                          {{"item_id", 3002},
                                           {"probability", 0.1},
                                           {"min_quantity", 1},
                                           {"max_quantity", 1}}}}}));
  for (std::size_t i = 1; i < data.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_LT(data.at(i - 1).at("id").get<long long>(),
              data.at(i).at("id").get<long long>());
  }
}

}  // namespace
}  // namespace ghost::scenario
