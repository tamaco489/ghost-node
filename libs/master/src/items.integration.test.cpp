#include "ghost/master/items.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>

#include "ghost/db/connection.hpp"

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

std::string load_failure(db::Connection& connection) {
  try {
    const Items items(connection);
  } catch (const std::runtime_error& error) {
    return error.what();
  }
  return "";
}

class ItemsDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override { run(*connection_, "TRUNCATE items"); }

  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(ItemsDatabaseTest, ReadsAllItemsOnce) {
  run(*connection_,
      "INSERT INTO items "
      "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
      "(1, '鉄の剣', 'weapon', 5, 1, NULL), "
      "(9000000000, '水薬 \"大\"', 'consumable', 2, 99, 40)");
  const Items items(*connection_);
  // 読んだあとの変更は、見えない
  run(*connection_, "TRUNCATE items");

  const http::Response* weapon = items.find_response(1);
  ASSERT_NE(weapon, nullptr);
  EXPECT_EQ(nlohmann::json::parse(weapon->body),
            nlohmann::json({{"id", 1},
                            {"name", "鉄の剣"},
                            {"category", "weapon"},
                            {"rarity", 5},
                            {"max_stack", 1},
                            {"stamina_recovery", nullptr}}));
  const http::Response* potion = items.find_response(9'000'000'000);
  ASSERT_NE(potion, nullptr);
  EXPECT_EQ(nlohmann::json::parse(potion->body),
            nlohmann::json({{"id", 9'000'000'000},
                            {"name", "水薬 \"大\""},
                            {"category", "consumable"},
                            {"rarity", 2},
                            {"max_stack", 99},
                            {"stamina_recovery", 40}}));
  EXPECT_EQ(items.find_response(2), nullptr);

  const Item* weapon_values = items.find(1);
  ASSERT_NE(weapon_values, nullptr);
  EXPECT_EQ(weapon_values->rarity, 5);
  EXPECT_EQ(weapon_values->max_stack, 1);
  EXPECT_EQ(weapon_values->stamina_recovery, std::nullopt);
  const Item* potion_values = items.find(9'000'000'000);
  ASSERT_NE(potion_values, nullptr);
  EXPECT_EQ(potion_values->rarity, 2);
  EXPECT_EQ(potion_values->max_stack, 99);
  EXPECT_EQ(potion_values->stamina_recovery, 40);
  EXPECT_EQ(items.find(2), nullptr);

  const Items::IdsByCategory ids{{"weapon", {1}},
                                 {"armor", {}},
                                 {"material", {}},
                                 {"consumable", {9'000'000'000}}};
  EXPECT_EQ(items.ids_by_category(), ids);
}

TEST_F(ItemsDatabaseTest, GuidesToLoadDataWhenEmpty) {
  const std::string failure = load_failure(*connection_);
  EXPECT_NE(failure.find("1 件もない"), std::string::npos) << failure;
  EXPECT_NE(failure.find("just db-load all"), std::string::npos) << failure;
}

}  // namespace
}  // namespace ghost::master
