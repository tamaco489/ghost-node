#include "draw.hpp"

#include <string_view>

namespace ghost::quest {
namespace {

// クエストの素材だけが引く列。ほかの抽選を足しても、結果がずれない
constexpr std::string_view kStream = "quest_drop";

constexpr std::int64_t kBasisPoints = 10'000;

}  // namespace

std::vector<DrawnItem> draw_items(
    sim::Random& random, const std::vector<master::QuestDrop>& drops) {
  std::vector<DrawnItem> items;
  items.reserve(drops.size());
  for (const master::QuestDrop& drop : drops) {
    const bool hit = random.uniform(kStream, 1, kBasisPoints) <=
                     drop.probability_basis_points;
    const auto quantity =
        random.uniform(kStream, drop.min_quantity, drop.max_quantity);
    if (hit) {
      items.push_back({.item_id = drop.item_id,
                       .quantity = static_cast<std::int32_t>(quantity)});
    }
  }
  return items;
}

}  // namespace ghost::quest
