#include "ghost/sim/clock.hpp"

#include <format>

namespace ghost::sim {

Clock::TimePoint SystemClock::now() const {
  return std::chrono::floor<TimePoint::duration>(
      // NOLINTNEXTLINE(bugprone-unsafe-functions): 本物の時刻は、ここだけで読む
      std::chrono::system_clock::now());
}

std::chrono::year_month_day japan_date(Clock::TimePoint time) {
  constexpr auto kOffset = std::chrono::hours{9};
  // time_point_cast は 0 に向けて丸めるので、1970 年より前の日付が 1 日ずれる
  // DOC: https://en.cppreference.com/w/cpp/chrono/time_point/floor
  return std::chrono::floor<std::chrono::days>(time + kOffset);
}

std::string to_utc_text(Clock::TimePoint time) {
  // %S は、時刻の型の細かさ (ミリ秒) まで書く
  // DOC: https://en.cppreference.com/w/cpp/chrono/system_clock/formatter
  return std::format("{:%Y-%m-%dT%H:%M:%S}Z", time);
}

}  // namespace ghost::sim
