#pragma once

#include <cstdint>
#include <optional>

#include "ghost/master/gachas.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::gacha {

// now に開催しているか。
[[nodiscard]] bool is_open(const master::Gacha& gacha,
                           sim::Clock::TimePoint now);

// roll は、0 以上 master::kGachaProbabilityTotal 未満の値。
// 中身の順に足した確率と roll を比べ、出るアイテムの item_id を返す。
[[nodiscard]] std::int64_t pick_item(const master::Gacha& gacha,
                                     std::int64_t roll);

// 無償のジェムから先に price だけ使った、あとの残高を返す。
// 合計が足りなければ nullopt を返す。
[[nodiscard]] std::optional<wallet::Balance> pay_gems(
    const wallet::Balance& balance, std::int64_t price);

}  // namespace ghost::gacha
