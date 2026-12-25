#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string_view>

namespace ghost::present {

// 報酬の種類。
enum class RewardType : std::uint8_t { kItem, kFreeGems, kCoins };

// DB と JSON での名前 (item、free_gems、coins)。
[[nodiscard]] std::string_view to_text(RewardType type);

// 知らない名前なら nullopt を返す。
[[nodiscard]] std::optional<RewardType> parse_reward_type(
    std::string_view text);

// 報酬。
struct Reward {
  RewardType type;
  // kItem のときだけ値がある
  std::optional<std::int64_t> item_id;
  // 合計すると 32 ビットを超えることがある
  std::int64_t quantity;
};

// 応答の本文にする。
[[nodiscard]] nlohmann::json to_json(const Reward& reward);

}  // namespace ghost::present
