#pragma once

#include <chrono>

namespace ghost::sim {

// 差し替えられる現在時刻。タイムアウトや遅延の測定には使わず、
// std::chrono::steady_clock を使う。
class Clock {
 public:
  using TimePoint = std::chrono::sys_time<std::chrono::milliseconds>;

  Clock() = default;
  virtual ~Clock() = default;

  Clock(const Clock&) = delete;
  Clock& operator=(const Clock&) = delete;
  Clock(Clock&&) = delete;
  Clock& operator=(Clock&&) = delete;

  [[nodiscard]] virtual TimePoint now() const = 0;
};

// OS の時刻を返す実物。ミリ秒より下は切り捨てる。
class SystemClock final : public Clock {
 public:
  [[nodiscard]] TimePoint now() const override;
};

// 日本時間 (UTC +9 時間に固定) の日付を返す。
// 年が std::chrono::year で表せる範囲 (-32767〜32767) の時刻を渡す。
[[nodiscard]] std::chrono::year_month_day japan_date(Clock::TimePoint time);

}  // namespace ghost::sim
