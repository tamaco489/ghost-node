#include <gtest/gtest.h>

#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

#include "ghost/db/connection.hpp"
#include "ghost/master/items.hpp"
#include "ghost/master/quests.hpp"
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
    run(*connection_, "TRUNCATE master_meta, items, quests, quest_drops");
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
        failure([](db::Connection& c) { const Quests q(c); })}) {
    SCOPED_TRACE(text);
    EXPECT_NE(text.find("just db-load all"), std::string::npos);
  }
}

}  // namespace
}  // namespace ghost::master
