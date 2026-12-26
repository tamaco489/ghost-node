#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "ghost/db/connection.hpp"

namespace ghost::master {

// レシピの素材と、1 回で使う数。
struct RecipeMaterial {
  std::int64_t item_id;
  std::int32_t quantity;
};

struct Recipe {
  std::int64_t id;
  std::int64_t output_item_id;
  // 1 回で使うコイン。0 は無料
  std::int64_t coins_cost;
  // 万分率 (0〜10000)
  std::int32_t success_rate_basis_points;
  // item_id の昇順
  std::vector<RecipeMaterial> materials;
};

// 合成のレシピのマスター。
// 起動のときに 1 回だけ読み、あとは変わらない。
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class Recipes {
 public:
  // recipes と recipe_materials の表をすべて読む。
  // 戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Recipes(db::Connection& connection);

  // レシピがなければ nullptr。指す先は、この Recipes を壊すまで変わらない。
  [[nodiscard]] const Recipe* find(std::int64_t id) const;

 private:
  std::unordered_map<std::int64_t, Recipe> recipes_;
};

}  // namespace ghost::master
