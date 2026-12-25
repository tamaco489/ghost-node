#include "ghost/master/recipes.hpp"

#include <string_view>

#include "ghost/db/error.hpp"
#include "ghost/master/no_data.hpp"

namespace ghost::master {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

struct Rows {
  db::Result recipes;
  db::Result materials;
};

// 2 つの表を同じトランザクションで読み、途中の入れ直しを見ないようにする。
Rows read_rows(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    Rows rows{.recipes = transaction->execute(
                  "SELECT id, output_item_id, coins_cost, success_rate "
                  "FROM recipes",
                  {}),
              .materials = transaction->execute(
                  "SELECT recipe_id, item_id, quantity FROM recipe_materials "
                  "ORDER BY recipe_id, item_id",
                  {})};
    transaction->commit();
    return rows;
  } catch (const db::Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      throw_no_data("レシピのマスターの表 (recipes、recipe_materials) がない");
    }
    throw;
  }
}

}  // namespace

Recipes::Recipes(db::Connection& connection) {
  const Rows rows = read_rows(connection);
  if (rows.recipes.rows.empty()) {
    throw_no_data("レシピのマスター (recipes) が 1 件もない");
  }
  recipes_.reserve(rows.recipes.rows.size());
  for (const db::Row& row : rows.recipes.rows) {
    const auto id = row.at(0).get<std::int64_t>();
    recipes_.emplace(
        id, Recipe{.id = id,
                   .output_item_id = row.at(1).get<std::int64_t>(),
                   .coins_cost = row.at(2).get<std::int64_t>(),
                   .success_rate_basis_points = row.at(3).get<std::int32_t>(),
                   .materials = {}});
  }
  for (const db::Row& row : rows.materials.rows) {
    const auto found = recipes_.find(row.at(0).get<std::int64_t>());
    if (found == recipes_.end()) {
      // 親のない素材は、SQL を生成するときに弾かれている。読み飛ばす
      continue;
    }
    found->second.materials.push_back(
        {.item_id = row.at(1).get<std::int64_t>(),
         .quantity = row.at(2).get<std::int32_t>()});
  }
}

const Recipe* Recipes::find(std::int64_t id) const {
  const auto found = recipes_.find(id);
  return found == recipes_.end() ? nullptr : &found->second;
}

}  // namespace ghost::master
