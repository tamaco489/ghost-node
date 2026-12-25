#include "ghost/user/stamina.hpp"

#include <algorithm>
#include <nlohmann/json.hpp>

namespace ghost::user {

Stamina stamina_at(const StoredStamina& stored, sim::Clock::TimePoint now) {
  std::int32_t current = stored.current;
  std::int32_t recovered = 0;
  if (current < kMaxStamina && now > stored.updated_at) {
    // 離れた日時では int32 に入らないことがあるので、上限で止めてから変換する
    const std::int64_t intervals =
        (now - stored.updated_at) / kStaminaRecoverInterval;
    recovered = static_cast<std::int32_t>(
        std::min<std::int64_t>(intervals, kMaxStamina));
    current = std::min(current + recovered, kMaxStamina);
  }
  if (current >= kMaxStamina) {
    return {
        .current = current, .next_recover_at = std::nullopt, .updated_at = now};
  }
  const auto updated_at =
      stored.updated_at + recovered * kStaminaRecoverInterval;
  return {.current = current,
          .next_recover_at = updated_at + kStaminaRecoverInterval,
          .updated_at = updated_at};
}

nlohmann::json to_json(const Stamina& stamina) {
  nlohmann::json next_recover_at = nullptr;
  if (stamina.next_recover_at) {
    next_recover_at = sim::to_utc_text(*stamina.next_recover_at);
  }
  return {{"current", stamina.current},
          {"max", kMaxStamina},
          {"recover_interval_seconds", kStaminaRecoverInterval.count()},
          {"next_recover_at", next_recover_at}};
}

}  // namespace ghost::user
