#include "ghost/present/reward.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace ghost::present {

std::string_view to_text(RewardType type) {
  switch (type) {
    case RewardType::kItem:
      return "item";
    case RewardType::kFreeGems:
      return "free_gems";
    case RewardType::kCoins:
      return "coins";
  }
  throw std::logic_error("知らない報酬の種類");
}

std::optional<RewardType> parse_reward_type(std::string_view text) {
  for (const RewardType type :
       {RewardType::kItem, RewardType::kFreeGems, RewardType::kCoins}) {
    if (text == to_text(type)) {
      return type;
    }
  }
  return std::nullopt;
}

nlohmann::json to_json(const Reward& reward) {
  return {{"type", std::string(to_text(reward.type))},
          {"item_id", reward.item_id ? nlohmann::json(*reward.item_id)
                                     : nlohmann::json(nullptr)},
          {"quantity", reward.quantity}};
}

}  // namespace ghost::present
