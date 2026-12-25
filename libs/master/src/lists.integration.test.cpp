#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>

#include "ghost/db/connection.hpp"
#include "ghost/master/events.hpp"
#include "ghost/master/gachas.hpp"
#include "ghost/master/items.hpp"
#include "ghost/master/login_bonus_rewards.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/master/recipes.hpp"
#include "ghost/master/version.hpp"

namespace ghost::master {
namespace {

std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-db で動かす");
  }
  return value;
}

std::unique_ptr<db::Connection> connect() {
  return db::connect({.host = environment("GHOST_TEST_DB_HOST"),
                      .user = environment("GHOST_TEST_DB_USER"),
                      .password = environment("GHOST_TEST_DB_PASSWORD"),
                      .database = environment("GHOST_TEST_SCHEMA_DB_NAME")});
}

// 1 つの SQL だけのトランザクションを確定する。
void run(db::Connection& connection, const std::string& sql) {
  const auto transaction = connection.begin();
  transaction->execute(sql, {});
  transaction->commit();
}

class MasterListsDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    run(*connection_,
        "TRUNCATE master_meta, items, quests, quest_drops, events, recipes, "
        "recipe_materials, login_bonus_rewards, gachas, gacha_items");
  }

  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(MasterListsDatabaseTest, ReadsVersionOnce) {
  run(*connection_,
      "INSERT INTO master_meta (version, loaded_at) VALUES "
      "('0123456789ab', '2026-12-24T13:00:00.123456+09:00')");
  const Version version(*connection_);
  // 読んだあとの変更は、見えない
  run(*connection_, "TRUNCATE master_meta");

  EXPECT_EQ(version.version(), "0123456789ab");
  EXPECT_EQ(nlohmann::json::parse(version.response().body),
            nlohmann::json({{"version", "0123456789ab"},
                            {"updated_at", "2026-12-24T04:00:00.123Z"}}));
}

TEST_F(MasterListsDatabaseTest, ReadsItemsInAscendingIdOrder) {
  run(*connection_,
      "INSERT INTO items "
      "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
      "(30, 'c', 'material', 1, 99, NULL), "
      "(10, 'a', 'weapon', 5, 1, NULL), "
      "(20, 'b', 'consumable', 2, 99, 40)");
  const Items items(*connection_);
  const nlohmann::json body = nlohmann::json::parse(items.list_response().body);
  ASSERT_EQ(body.at("data").size(), 3U);
  EXPECT_EQ(body.at("data").at(0).at("id"), 10);
  EXPECT_EQ(body.at("data").at(1).at("id"), 20);
  EXPECT_EQ(body.at("data").at(2).at("id"), 30);
  EXPECT_EQ(body.at("data").at(1),
            nlohmann::json::parse(items.find_response(20)->body));
}

TEST_F(MasterListsDatabaseTest, ReadsQuestsWithDrops) {
  run(*connection_,
      "INSERT INTO quests (id, name, stamina_cost) VALUES "
      "(2, '洞窟', 10), (1, '草原', 5)");
  run(*connection_,
      "INSERT INTO quest_drops "
      "(quest_id, item_id, probability, min_quantity, max_quantity) VALUES "
      "(1, 20, 10000, 1, 1), (1, 10, 2500, 1, 3)");
  const Quests quests(*connection_);
  EXPECT_EQ(nlohmann::json::parse(quests.list_response().body),
            nlohmann::json({{"data",
                             {{{"id", 1},
                               {"name", "草原"},
                               {"stamina_cost", 5},
                               {"drops",
                                {{{"item_id", 10},
                                  {"probability", 0.25},
                                  {"min_quantity", 1},
                                  {"max_quantity", 3}},
                                 {{"item_id", 20},
                                  {"probability", 1.0},
                                  {"min_quantity", 1},
                                  {"max_quantity", 1}}}}},
                              {{"id", 2},
                               {"name", "洞窟"},
                               {"stamina_cost", 10},
                               {"drops", nlohmann::json::array()}}}}}));
}

TEST_F(MasterListsDatabaseTest, ReadsRecipesOnce) {
  run(*connection_,
      "INSERT INTO recipes (id, output_item_id, coins_cost, success_rate) "
      "VALUES (9000000000, 1002, 5000000000, 7000)");
  run(*connection_,
      "INSERT INTO recipe_materials (recipe_id, item_id, quantity) VALUES "
      "(9000000000, 3031, 2), (9000000000, 3001, 10)");
  const Recipes recipes(*connection_);
  // 読んだあとの変更は、見えない
  run(*connection_, "TRUNCATE recipes, recipe_materials");

  const Recipe* recipe = recipes.find(9'000'000'000);
  ASSERT_NE(recipe, nullptr);
  EXPECT_EQ(recipe->output_item_id, 1002);
  EXPECT_EQ(recipe->coins_cost, 5'000'000'000);
  EXPECT_EQ(recipe->success_rate_basis_points, 7000);
  ASSERT_EQ(recipe->materials.size(), 2U);
  EXPECT_EQ(recipe->materials[0].item_id, 3001);
  EXPECT_EQ(recipe->materials[0].quantity, 10);
  EXPECT_EQ(recipe->materials[1].item_id, 3031);
  EXPECT_EQ(recipes.find(1), nullptr);
}

TEST_F(MasterListsDatabaseTest, ReadsEventsOnce) {
  run(*connection_,
      "INSERT INTO events (id, name, type, starts_at, ends_at) VALUES "
      "(9000000000, '襲来', 'raid', '2026-01-02T09:00:00+09:00', "
      "'2026-02-01T00:00:00.123456Z'), "
      "(1, 'スコア', 'ranking', '2026-01-01T00:00:00Z', "
      "'2026-02-01T00:00:00Z')");
  const Events events(*connection_);
  // 読んだあとの変更は、見えない
  run(*connection_, "TRUNCATE events");

  ASSERT_EQ(events.events().size(), 2U);
  EXPECT_EQ(events.events().at(0).id, 1);
  const Event& raid = events.events().at(1);
  EXPECT_EQ(raid.id, 9'000'000'000);
  EXPECT_EQ(raid.name, "襲来");
  EXPECT_EQ(raid.type, "raid");
  EXPECT_EQ(sim::to_utc_text(raid.starts_at), "2026-01-02T00:00:00.000Z");
  EXPECT_EQ(sim::to_utc_text(raid.ends_at), "2026-02-01T00:00:00.123Z");
}

TEST_F(MasterListsDatabaseTest, ReadsGachasInItemIdOrder) {
  run(*connection_,
      "INSERT INTO gachas (id, starts_at, ends_at, price_single, price_ten) "
      "VALUES (9000000000, '2026-01-02T09:00:00+09:00', "
      "'2026-02-01T00:00:00.123456Z', 300, 3000)");
  run(*connection_,
      "INSERT INTO gacha_items (gacha_id, item_id, probability) VALUES "
      "(9000000000, 30, 1000), (9000000000, 10, 7000), "
      "(9000000000, 20, 2000)");
  const Gachas gachas(*connection_);

  const Gacha* gacha = gachas.find(9'000'000'000);
  ASSERT_NE(gacha, nullptr);
  EXPECT_EQ(sim::to_utc_text(gacha->starts_at), "2026-01-02T00:00:00.000Z");
  EXPECT_EQ(sim::to_utc_text(gacha->ends_at), "2026-02-01T00:00:00.123Z");
  EXPECT_EQ(gacha->price_single, 300);
  EXPECT_EQ(gacha->price_ten, 3000);
  ASSERT_EQ(gacha->items.size(), 3U);
  EXPECT_EQ(gacha->items.at(0).item_id, 10);
  EXPECT_EQ(gacha->items.at(0).probability_basis_points, 7000);
  EXPECT_EQ(gacha->items.at(1).item_id, 20);
  EXPECT_EQ(gacha->items.at(2).item_id, 30);
}

TEST_F(MasterListsDatabaseTest, ReadsLoginBonusRewardsInOrderOfDay) {
  run(*connection_,
      "INSERT INTO login_bonus_rewards (day, reward_type, item_id, quantity) "
      "VALUES (7, 'free_gems', NULL, 70), (2, 'item', 9000000000, 20), "
      "(3, 'coins', NULL, 30), (4, 'coins', NULL, 40), "
      "(5, 'coins', NULL, 50), (6, 'coins', NULL, 60), "
      "(1, 'coins', NULL, 10)");
  const LoginBonusRewards master(*connection_);
  const auto& rewards = master.rewards();
  ASSERT_EQ(rewards.size(), kLoginBonusCycleDays);
  for (std::size_t i = 0; i < rewards.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(rewards.at(i).quantity, static_cast<std::int32_t>(i + 1) * 10);
  }
  EXPECT_EQ(rewards.at(0).type, "coins");
  EXPECT_EQ(rewards.at(0).item_id, std::nullopt);
  EXPECT_EQ(rewards.at(1).type, "item");
  EXPECT_EQ(rewards.at(1).item_id, 9'000'000'000);
  EXPECT_EQ(rewards.at(6).type, "free_gems");
}

TEST_F(MasterListsDatabaseTest, GuidesToLoadDataWhenEmpty) {
  const auto failure = [this](auto load) -> std::string {
    try {
      load(*connection_);
    } catch (const std::runtime_error& error) {
      return error.what();
    }
    return "";
  };
  for (const std::string& text :
       {failure([](db::Connection& c) { const Version v(c); }),
        failure([](db::Connection& c) { const Quests q(c); }),
        failure([](db::Connection& c) { const Recipes r(c); }),
        failure([](db::Connection& c) { const Events e(c); }),
        failure([](db::Connection& c) { const LoginBonusRewards r(c); }),
        failure([](db::Connection& c) { const Gachas g(c); })}) {
    SCOPED_TRACE(text);
    EXPECT_NE(text.find("just db-load all"), std::string::npos);
  }
}

}  // namespace
}  // namespace ghost::master
