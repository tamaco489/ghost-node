#pragma once

#include <chrono>
#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>

#include "ghost/sim/clock.hpp"

namespace ghost::user {

// 時間で回復する上限。アイテムでは、これを超えて回復できる。
inline constexpr std::int32_t kMaxStamina = 100;
// 1 回復するまでの時間。
inline constexpr std::chrono::seconds kStaminaRecoverInterval{300};

// DB に持つスタミナ。最後に更新したときの値と、回復の計算の起点。
struct StoredStamina {
  std::int32_t current;
  sim::Clock::TimePoint updated_at;
};

// ある時刻のスタミナ。
struct Stamina {
  std::int32_t current;
  // 次に 1 回復する時刻。current が kMaxStamina 以上なら nullopt
  std::optional<sim::Clock::TimePoint> next_recover_at;
  // current を増減して DB に書くときに、一緒に書く updated_at。
  // 1 回復に満たない端数の時間は、次の回復に持ち越す。
  // kMaxStamina 以上だった間の時間は、
  // 使った分がすぐに戻らないように、持ち越さない
  sim::Clock::TimePoint updated_at;
};

// stored から now までの回復を計算する。
// kMaxStamina を超えている分は減らさない。
// now が updated_at より前なら、回復も減りもしない。
//
// スタミナを使う処理と回復する処理は、必ずこの関数で今の値を求めてから変える。
[[nodiscard]] Stamina stamina_at(const StoredStamina& stored,
                                 sim::Clock::TimePoint now);

// 応答の本文にする。
[[nodiscard]] nlohmann::json to_json(const Stamina& stamina);

}  // namespace ghost::user
