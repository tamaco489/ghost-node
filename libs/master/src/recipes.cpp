#include "ghost/master/recipes.hpp"

#include <memory>

#include "ghost/db/loaded_table.hpp"

namespace ghost::master {
namespace {

struct Rows {
  db::Result recipes;
  db::Result materials;
};

// 2 つの表を同じトランザクションで読み、途中の入れ直しを見ないようにする。
Rows read_rows(db::Connection& connection) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  Rows rows{
    .recipes = db::execute_on_loaded_table(
      *transaction,
      "SELECT id, output_item_id, coins_cost, success_rate "
      "FROM recipes",
      "レシピのマスターの表 (recipes、recipe_materials) がない"
    ),
    .materials = db::execute_on_loaded_table(
      *transaction,
      "SELECT recipe_id, item_id, quantity FROM recipe_materials "
      "ORDER BY recipe_id, item_id",
      "レシピのマスターの表 (recipes、recipe_materials) がない"
    )
  };
  transaction->commit();
  return rows;
}

}  // namespace

Recipes::Recipes(db::Connection& connection) {
  const Rows rows = read_rows(connection);
  if (rows.recipes.rows.empty()) {
    db::throw_no_data("レシピのマスター (recipes) が 1 件もない");
  }
  recipes_.reserve(rows.recipes.rows.size());
  for (const db::Row& row : rows.recipes.rows) {
    const auto id = row.at(0).get<std::int64_t>();
    recipes_.emplace(
      id, Recipe{
            .id = id,
            .output_item_id = row.at(1).get<std::int64_t>(),
            .coins_cost = row.at(2).get<std::int64_t>(),
            .success_rate_basis_points = row.at(3).get<std::int32_t>(),
            .materials = {}
          }
    );
  }
  for (const db::Row& row : rows.materials.rows) {
    const std::unordered_map<std::int64_t, Recipe>::iterator found =
      recipes_.find(row.at(0).get<std::int64_t>());
    if (found == recipes_.end()) {
      // 親のない素材は、SQL を生成するときに弾かれている。読み飛ばす
      continue;
    }
    found->second.materials.push_back(
      {.item_id = row.at(1).get<std::int64_t>(),
       .quantity = row.at(2).get<std::int32_t>()}
    );
  }
}

const Recipe* Recipes::find(std::int64_t id) const {
  const std::unordered_map<std::int64_t, Recipe>::const_iterator found =
    recipes_.find(id);
  return found == recipes_.end() ? nullptr : &found->second;
}

}  // namespace ghost::master
