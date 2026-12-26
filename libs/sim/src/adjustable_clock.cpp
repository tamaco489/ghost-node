#include "ghost/sim/adjustable_clock.hpp"

namespace ghost::sim {

AdjustableClock::AdjustableClock(const Clock& base) : base_(base) {}

Clock::TimePoint AdjustableClock::now() const { return read().now; }

AdjustableClock::Reading AdjustableClock::read() const {
  // 実時間もロックの中で読む。
  // 外で読むと、切り替えの前に読んだ古い実時間に新しい offset_ を足してしまう。
  // その結果、動き始めた時刻より前を返すことがある
  const std::scoped_lock lock(mutex_);
  if (fixed_) {
    return {.mode = mode_, .now = *fixed_};
  }
  return {.mode = mode_, .now = base_.now() + offset_};
}

void AdjustableClock::use_real() {
  const std::scoped_lock lock(mutex_);
  mode_ = Mode::kReal;
  fixed_.reset();
  offset_ = TimePoint::duration::zero();
}

void AdjustableClock::set_fixed(TimePoint time) {
  const std::scoped_lock lock(mutex_);
  mode_ = Mode::kFixed;
  fixed_ = time;
}

void AdjustableClock::advance(std::chrono::seconds seconds) {
  const std::scoped_lock lock(mutex_);
  if (fixed_) {
    // 止まっていた時刻と実時間の差から始める
    offset_ = *fixed_ - base_.now();
    fixed_.reset();
  }
  mode_ = Mode::kOffset;
  offset_ += seconds;
}

}  // namespace ghost::sim
