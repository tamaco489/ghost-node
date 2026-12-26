#include "user_present_change.hpp"

#include <cstddef>
#include <limits>
#include <utility>

#include "date_time.hpp"

namespace ghost::admin {
namespace {

constexpr std::int64_t kMaxQuantity = 1'000'000'000;
// 1 個ずつ別の枠になるアイテムは、受け取ると、数と同じだけ行を書く
constexpr std::int64_t kMaxSeparateQuantity = 100;

constexpr const char* kDefaultMessage = "テスト用のプレゼント";

std::variant<present::Reward, http::Error> to_reward(
  const std::string& label,
  const PresentInput& input,
  const master::Items& items
) {
  const std::optional<present::RewardType> type =
    present::parse_reward_type(input.reward_type);
  if (!type) {
    return http::invalid_parameter(
      label + R"(: type must be "item", "free_gems", or "coins")"
    );
  }
  if ((*type == present::RewardType::kItem) != input.item_id.has_value()) {
    return http::invalid_parameter(
      label + R"(: item_id must be an integer if type is "item", )"
              "and null otherwise"
    );
  }
  const master::Item* item =
    input.item_id ? items.find(*input.item_id) : nullptr;
  if (item != nullptr && item->max_stack == 1 &&
      input.quantity > kMaxSeparateQuantity) {
    return http::invalid_parameter(
      label + ": quantity of an item that cannot be stacked must be at most " +
      std::to_string(kMaxSeparateQuantity)
    );
  }
  return present::Reward{
    .type = *type, .item_id = input.item_id, .quantity = input.quantity
  };
}

std::variant<present::NewPresent, http::Error> to_new_present(
  const std::string& label,
  const PresentInput& input,
  const master::Items& items
) {
  std::variant<present::Reward, http::Error> reward =
    to_reward(label + ": reward", input, items);
  if (auto* error = std::get_if<http::Error>(&reward)) {
    return std::move(*error);
  }
  std::string message = input.message.value_or(kDefaultMessage);
  // PostgreSQL の text に入らない
  if (message.find('\0') != std::string::npos) {
    return http::invalid_parameter(label + ": message must not contain a NUL");
  }
  std::variant<std::optional<sim::Clock::TimePoint>, http::Error> created_at =
    parse_optional_date_time(label + ": created_at", input.created_at);
  if (auto* error = std::get_if<http::Error>(&created_at)) {
    return std::move(*error);
  }
  std::variant<std::optional<sim::Clock::TimePoint>, http::Error> expires_at =
    parse_optional_date_time(label + ": expires_at", input.expires_at);
  if (auto* error = std::get_if<http::Error>(&expires_at)) {
    return std::move(*error);
  }
  return present::NewPresent{
    .reward = std::get<present::Reward>(reward),
    .message = std::move(message),
    .created_at = std::get<0>(created_at),
    .expires_at = std::get<0>(expires_at)
  };
}

}  // namespace

std::optional<std::vector<PresentInput>> read_presents(http::JsonBody& body) {
  std::vector<PresentInput> inputs;
  const bool found = body.optional_objects(
    "presents", http::UnknownFields::kReject,
    [&inputs](http::JsonBody& fields) {
      PresentInput input{};
      fields.required_object(
        "reward", http::UnknownFields::kReject,
        [&input](http::JsonBody& reward) {
          input.reward_type = reward.required_string("type");
          input.item_id = reward.required_nullable_integer(
            "item_id", 1, std::numeric_limits<std::int64_t>::max()
          );
          input.quantity = reward.required_integer("quantity", 1, kMaxQuantity);
        }
      );
      input.message = fields.optional_string("message");
      input.created_at = fields.optional_string("created_at");
      input.expires_at = fields.optional_nullable_string("expires_at");
      inputs.push_back(std::move(input));
    }
  );
  if (!found) {
    return std::nullopt;
  }
  return inputs;
}

std::variant<std::vector<present::NewPresent>, http::Error> to_new_presents(
  const std::vector<PresentInput>& inputs,
  const master::Items& items
) {
  std::vector<present::NewPresent> presents;
  presents.reserve(inputs.size());
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    std::variant<present::NewPresent, http::Error> present = to_new_present(
      "presents[" + std::to_string(i) + "]", inputs.at(i), items
    );
    if (auto* error = std::get_if<http::Error>(&present)) {
      return std::move(*error);
    }
    presents.push_back(std::get<present::NewPresent>(std::move(present)));
  }
  return presents;
}

}  // namespace ghost::admin
