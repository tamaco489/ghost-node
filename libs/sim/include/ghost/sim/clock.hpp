#pragma once

#include <chrono>

namespace ghost::sim {

// 差し替えられる現在時刻。タイムアウトや遅延の測定には使わず、
// std::chrono::steady_clock を使う。
class Clock {
 public:
  using TimePoint = std::chrono::system_clock::time_point;

  Clock() = default;
  virtual ~Clock() = default;

  Clock(const Clock&) = delete;
  Clock& operator=(const Clock&) = delete;
  Clock(Clock&&) = delete;
  Clock& operator=(Clock&&) = delete;

  [[nodiscard]] virtual TimePoint now() const = 0;
};

// OS の時刻を返す実物。
class SystemClock final : public Clock {
 public:
  [[nodiscard]] TimePoint now() const override;
};

}  // namespace ghost::sim
