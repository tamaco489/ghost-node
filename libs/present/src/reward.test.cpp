#include "ghost/present/reward.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

namespace ghost::present {
namespace {

TEST(Reward, ParsesOnlyKnownTypes) {
  for (const RewardType type :
       {RewardType::kItem, RewardType::kFreeGems, RewardType::kCoins}) {
    SCOPED_TRACE(to_text(type));
    EXPECT_EQ(parse_reward_type(to_text(type)), type);
  }
  EXPECT_EQ(parse_reward_type(""), std::nullopt);
  EXPECT_EQ(parse_reward_type("Coins"), std::nullopt);
  EXPECT_EQ(parse_reward_type("paid_gems"), std::nullopt);
}

TEST(Reward, WritesNullForCurrency) {
  EXPECT_EQ(
      to_json(Reward{.type = RewardType::kItem,
                     .item_id = 4001,
                     .quantity = 9'000'000'000}),
      nlohmann::json(
          {{"type", "item"}, {"item_id", 4001}, {"quantity", 9'000'000'000}}));
  EXPECT_EQ(
      to_json(Reward{.type = RewardType::kFreeGems,
                     .item_id = std::nullopt,
                     .quantity = 1}),
      nlohmann::json(
          {{"type", "free_gems"}, {"item_id", nullptr}, {"quantity", 1}}));
}

}  // namespace
}  // namespace ghost::present
