#pragma once

#include <chrono>

#include "ghost/db/value.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::limited_item {

// timestamptz の列を、ミリ秒に切り捨てて読む。
inline sim::Clock::TimePoint to_time_point(const db::Value& value) {
  return std::chrono::floor<std::chrono::milliseconds>(
      value.get<db::Timestamp>());
}

}  // namespace ghost::limited_item
