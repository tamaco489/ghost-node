#include "ghost/master/recipes.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "test_master.hpp"

namespace ghost::master {
namespace {

TEST(MasterRecipes, FindsRecipeWithMaterials) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{1}, std::int64_t{1002}, std::int64_t{5'000'000'000}, 7000},
       {std::int64_t{2}, std::int64_t{1004}, std::int64_t{0}, 10000}},
      {{std::int64_t{1}, std::int64_t{3001}, 10},
       {std::int64_t{1}, std::int64_t{3031}, 2},
       // 親のない素材は読み飛ばす
       {std::int64_t{3}, std::int64_t{3001}, 1}}});
  const Recipes recipes(connection);
  const Recipe* recipe = recipes.find(1);
  ASSERT_NE(recipe, nullptr);
  EXPECT_EQ(recipe->id, 1);
  EXPECT_EQ(recipe->output_item_id, 1002);
  EXPECT_EQ(recipe->coins_cost, 5'000'000'000);
  EXPECT_EQ(recipe->success_rate_basis_points, 7000);
  ASSERT_EQ(recipe->materials.size(), 2U);
  EXPECT_EQ(recipe->materials[0].item_id, 3001);
  EXPECT_EQ(recipe->materials[0].quantity, 10);
  EXPECT_EQ(recipe->materials[1].item_id, 3031);
  EXPECT_EQ(recipe->materials[1].quantity, 2);
  ASSERT_NE(recipes.find(2), nullptr);
  EXPECT_TRUE(recipes.find(2)->materials.empty());
  EXPECT_EQ(recipes.find(3), nullptr);
}

TEST(MasterRecipes, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Recipes>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}, {}})),
            "レシピのマスター (recipes) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure<Recipes>(
                FakeConnection(db::Error("failed", "42P01", false))),
            "レシピのマスターの表 (recipes、recipe_materials) がない。"
            "just db-load all でデータを入れてから、もう一度起動する");
}

}  // namespace
}  // namespace ghost::master
