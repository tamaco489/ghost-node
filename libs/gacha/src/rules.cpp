#include "rules.hpp"

#include <algorithm>
#include <stdexcept>

namespace ghost::gacha {

bool is_open(const master::Gacha& gacha, sim::Clock::TimePoint now) {
  return gacha.starts_at <= now && now < gacha.ends_at;
}

std::int64_t pick_item(const master::Gacha& gacha, std::int64_t roll) {
  std::int64_t cumulative = 0;
  for (const master::GachaItem& item : gacha.items) {
    cumulative += item.probability_basis_points;
    if (roll < cumulative) {
      return item.item_id;
    }
  }
  throw std::invalid_argument("引いた値が、ガチャの確率の合計以上になっている");
}

std::optional<wallet::Balance> pay_gems(const wallet::Balance& balance,
                                        std::int64_t price) {
  // 残高の合計は 64 ビットを超えうるので、足さずに比べる
  const std::int64_t from_free = std::min(balance.free_gems, price);
  const std::int64_t from_paid = price - from_free;
  if (balance.paid_gems < from_paid) {
    return std::nullopt;
  }
  return wallet::Balance{.paid_gems = balance.paid_gems - from_paid,
                         .free_gems = balance.free_gems - from_free,
                         .coins = balance.coins};
}

}  // namespace ghost::gacha
