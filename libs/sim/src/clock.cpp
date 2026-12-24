#include "ghost/sim/clock.hpp"

namespace ghost::sim {

Clock::TimePoint SystemClock::now() const {
  return std::chrono::floor<TimePoint::duration>(
      std::chrono::system_clock::now());
}

std::chrono::year_month_day japan_date(Clock::TimePoint time) {
  constexpr auto kOffset = std::chrono::hours{9};
  // time_point_cast は 0 に向けて丸めるので、1970 年より前の日付が 1 日ずれる
  // DOC: https://en.cppreference.com/w/cpp/chrono/time_point/floor
  return std::chrono::floor<std::chrono::days>(time + kOffset);
}

}  // namespace ghost::sim
