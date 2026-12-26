#include "user_inventory_change.hpp"

#include <cstdint>
#include <limits>
#include <set>
#include <string>

namespace ghost::admin {

std::optional<std::vector<inventory::NewSlot>> read_inventory(
    http::JsonBody& body) {
  std::vector<inventory::NewSlot> slots;
  const bool found = body.optional_objects(
      "inventory", http::UnknownFields::kReject,
      [&slots](http::JsonBody& fields) {
        const auto item_id = fields.required_integer(
            "item_id", 1, std::numeric_limits<std::int64_t>::max());
        const auto quantity = fields.required_integer(
            "quantity", 1, std::numeric_limits<std::int32_t>::max());
        slots.push_back({.item_id = item_id,
                         .quantity = static_cast<std::int32_t>(quantity)});
      });
  if (!found) {
    return std::nullopt;
  }
  return slots;
}

std::optional<http::Error> check_slots(
    const std::vector<inventory::NewSlot>& slots, const master::Items& items) {
  std::set<std::int64_t> stacked;
  for (const inventory::NewSlot& slot : slots) {
    const master::Item* item = items.find(slot.item_id);
    if (item == nullptr) {
      continue;
    }
    const std::string name = "item " + std::to_string(slot.item_id);
    if (slot.quantity > item->max_stack) {
      return http::invalid_parameter("inventory: quantity of " + name +
                                     " must be at most " +
                                     std::to_string(item->max_stack));
    }
    if (item->max_stack > 1 && !stacked.insert(slot.item_id).second) {
      return http::invalid_parameter("inventory: " + name +
                                     " is stackable and must appear once");
    }
  }
  return std::nullopt;
}

}  // namespace ghost::admin
