#include "user_limited_item_change.hpp"

#include <cstddef>
#include <limits>
#include <optional>
#include <set>

namespace ghost::admin {

std::vector<LimitedItemInput> read_limited_items(http::JsonBody& body) {
  std::vector<LimitedItemInput> inputs;
  body.optional_objects(
    "limited_items", http::UnknownFields::kReject,
    [&inputs](http::JsonBody& fields) {
      const std::int64_t id = fields.required_integer(
        "limited_item_id", 1, std::numeric_limits<std::int64_t>::max()
      );
      inputs.push_back(
        {.limited_item_id = id, .status = fields.required_string("status")}
      );
    }
  );
  return inputs;
}

std::variant<std::vector<limited_item::UserStatus>, http::Error> to_user_items(
  const std::vector<LimitedItemInput>& inputs
) {
  std::vector<limited_item::UserStatus> items;
  items.reserve(inputs.size());
  std::set<std::int64_t> ids;
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    const LimitedItemInput& input = inputs.at(i);
    const std::optional<limited_item::ReservationStatus> status =
      limited_item::parse_reservation_status(input.status);
    if (!status) {
      return http::invalid_parameter(
        "limited_items[" + std::to_string(i) +
        R"(]: status must be "none", "reserved", or "purchased")"
      );
    }
    if (!ids.insert(input.limited_item_id).second) {
      return http::invalid_parameter(
        "limited_items: limited item " + std::to_string(input.limited_item_id) +
        " must appear once"
      );
    }
    items.push_back(
      {.limited_item_id = input.limited_item_id, .status = *status}
    );
  }
  return items;
}

}  // namespace ghost::admin
