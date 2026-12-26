#include <gtest/gtest.h>

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/master/items.hpp"
#include "ghost/master/version.hpp"
#include "ghost/server/handler.hpp"
#include "test_master.hpp"

namespace ghost::master {
namespace {

Items make_items() {
  FakeConnection connection(
    std::vector<std::vector<db::Row>>{
      {{std::int64_t{1001}, "鉄の剣", "weapon", 3, 1,
        std::optional<std::int32_t>()},
       {std::int64_t{4001}, "水薬", "consumable", 1, 99, 10}}
    }
  );
  return Items(connection);
}

TEST(MasterItemList, ReturnsAllItemsWithEtag) {
  const Items items = make_items();
  const Version version = make_version();
  const http::Response response = run(item_list_handler(items, version));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(header_of(response, "ETag"), "\"0123456789ab\"");
  EXPECT_EQ(
    nlohmann::json::parse(response.body), nlohmann::json(
                                            {{"data",
                                              {{{"id", 1001},
                                                {"name", "鉄の剣"},
                                                {"category", "weapon"},
                                                {"rarity", 3},
                                                {"max_stack", 1},
                                                {"stamina_recovery", nullptr}},
                                               {{"id", 4001},
                                                {"name", "水薬"},
                                                {"category", "consumable"},
                                                {"rarity", 1},
                                                {"max_stack", 99},
                                                {"stamina_recovery", 10}}}}}
                                          )
  );
}

TEST(MasterItemList, ReturnsNotModifiedWhenEtagMatches) {
  const Items items = make_items();
  const Version version = make_version();
  const server::Handler handler = item_list_handler(items, version);
  const http::Response response =
    run(handler, {{.name = "if-none-match", .value = "\"0123456789ab\""}});
  EXPECT_EQ(response.status, 304);
  EXPECT_TRUE(response.body.empty());
  EXPECT_EQ(header_of(response, "ETag"), "\"0123456789ab\"");
}

TEST(MasterItemList, ReturnsBodyWhenEtagDiffers) {
  const Items items = make_items();
  const Version version = make_version();
  const server::Handler handler = item_list_handler(items, version);
  const http::Response response =
    run(handler, {{.name = "If-None-Match", .value = "\"zzzzzzzzzzzz\""}});
  EXPECT_EQ(response.status, 200);
  EXPECT_FALSE(response.body.empty());
}

}  // namespace
}  // namespace ghost::master
