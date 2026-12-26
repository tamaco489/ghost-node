#pragma once

#include <chrono>

#include "ghost/sim/clock.hpp"

namespace ghost::sim {

// マイクロ秒の時刻 (DB の timestamptz など) を、ミリ秒に切り捨てる。
[[nodiscard]] inline Clock::TimePoint floor_to_milliseconds(
    std::chrono::sys_time<std::chrono::microseconds> time) {
  return std::chrono::floor<std::chrono::milliseconds>(time);
}

}  // namespace ghost::sim
