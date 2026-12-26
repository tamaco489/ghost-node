#include "ghost/master/quests.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <nlohmann/json.hpp>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "ghost/http/response_writer.hpp"
#include "test_master.hpp"

namespace ghost::master {
namespace {

Quests make_quests() {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{1}, "草原", 5}, {std::int64_t{2}, "洞窟", 10}},
      {{std::int64_t{1}, std::int64_t{1001}, 2500, 1, 3},
       {std::int64_t{1}, std::int64_t{4001}, 10000, 1, 1}}});
  return Quests(connection);
}

TEST(MasterQuests, ReturnsQuestsWithDrops) {
  const Quests quests = make_quests();
  const http::Response response = run(quest_list_handler(quests));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_FALSE(header_of(response, "ETag").has_value());
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"data",
                             {{{"id", 1},
                               {"name", "草原"},
                               {"stamina_cost", 5},
                               {"drops",
                                {{{"item_id", 1001},
                                  {"probability", 0.25},
                                  {"min_quantity", 1},
                                  {"max_quantity", 3}},
                                 {{"item_id", 4001},
                                  {"probability", 1.0},
                                  {"min_quantity", 1},
                                  {"max_quantity", 1}}}}},
                              {{"id", 2},
                               {"name", "洞窟"},
                               {"stamina_cost", 10},
                               {"drops", nlohmann::json::array()}}}}}));
}

TEST(MasterQuests, FindsQuestById) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{10}, "草原", 5}, {std::int64_t{12}, "洞窟", 10}}, {}});
  const Quests quests(connection);
  for (const std::int64_t id : {10, 12}) {
    SCOPED_TRACE(id);
    const Quest* quest = quests.find(id);
    ASSERT_NE(quest, nullptr);
    EXPECT_EQ(quest->id, id);
  }
  for (const std::int64_t id : {1, 11, 13}) {
    SCOPED_TRACE(id);
    EXPECT_EQ(quests.find(id), nullptr);
  }
}

TEST(MasterQuests, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Quests>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}, {}})),
            "クエストのマスター (quests) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(
      load_failure<Quests>(FakeConnection(db::Error("failed", "42P01", false))),
      "クエストのマスターの表 (quests、quest_drops) がない。"
      "just db-load all でデータを入れてから、もう一度起動する");
}

}  // namespace
}  // namespace ghost::master
