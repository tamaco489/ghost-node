#pragma once

#include <cstdint>
#include <vector>

#include "ghost/master/quests.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::quest {

// 抽選で当たったアイテムと数。
struct DrawnItem {
  std::int64_t item_id;
  std::int32_t quantity;
};

// drops の候補を順に抽選し、当たったものだけを同じ順に返す。
// 数は、min_quantity から max_quantity までを同じ割合で選ぶ。
//
// 外れた候補でも、当たりと数の 2 回を必ず引く。
// 当たり外れや確率によって、
// 後ろの候補と次の抽選の結果がずれないようにするため。
[[nodiscard]] std::vector<DrawnItem> draw_items(
  const std::vector<master::QuestDrop>& drops,
  sim::Random& random
);

}  // namespace ghost::quest
