#include "draw.hpp"

namespace ghost::quest {
namespace {

constexpr std::int64_t kBasisPoints = 10'000;

}  // namespace

std::vector<DrawnItem> draw_items(const std::vector<master::QuestDrop>& drops,
                                  sim::Random& random) {
  std::vector<DrawnItem> items;
  items.reserve(drops.size());
  for (const master::QuestDrop& drop : drops) {
    const bool hit = random.uniform(sim::kDrawStream, 1, kBasisPoints) <=
                     drop.probability_basis_points;
    const auto quantity =
        random.uniform(sim::kDrawStream, drop.min_quantity, drop.max_quantity);
    if (hit) {
      items.push_back({.item_id = drop.item_id,
                       .quantity = static_cast<std::int32_t>(quantity)});
    }
  }
  return items;
}

}  // namespace ghost::quest
