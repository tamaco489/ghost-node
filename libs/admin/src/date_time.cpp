#include "date_time.hpp"

#include <chrono>
#include <format>
#include <utility>

#include "ghost/sim/rfc3339.hpp"

namespace ghost::admin {

bool is_in_clock_range(sim::Clock::TimePoint time) {
  return time >= kClockBegin && time < kClockEnd;
}

std::string clock_range_text() {
  return "from " + sim::to_utc_text(kClockBegin) + " to " +
         sim::to_utc_text(kClockEnd - sim::Clock::TimePoint::duration{1});
}

std::variant<sim::Clock::TimePoint, http::Error> parse_date_time(
  std::string_view name,
  const std::string& text
) {
  const std::optional<sim::Clock::TimePoint> time = sim::parse_rfc3339(text);
  if (!time) {
    return http::invalid_parameter(
      std::format(
        "{} must be an existing RFC 3339 date-time with a time offset, such "
        "as 2026-12-24T12:00:00+09:00",
        name
      )
    );
  }
  if (!is_in_clock_range(*time)) {
    return http::invalid_parameter(
      std::format("{} must be {}", name, clock_range_text())
    );
  }
  return *time;
}

std::variant<std::optional<sim::Clock::TimePoint>, http::Error>
parse_optional_date_time(
  std::string_view name,
  const std::optional<std::string>& text
) {
  if (!text) {
    return std::optional<sim::Clock::TimePoint>();
  }
  std::variant<sim::Clock::TimePoint, http::Error> result =
    parse_date_time(name, *text);
  if (auto* error = std::get_if<http::Error>(&result)) {
    return std::move(*error);
  }
  return std::optional(std::get<sim::Clock::TimePoint>(result));
}

std::variant<std::chrono::sys_days, http::Error> parse_date(
  std::string_view name,
  const std::string& text
) {
  using std::chrono::days;
  // 日付だけの文字列でなければ、時刻を足すと、日時として読めなくなる
  const std::optional<sim::Clock::TimePoint> time =
    sim::parse_rfc3339(text + "T00:00:00Z");
  if (!time) {
    return http::invalid_parameter(
      std::format("{} must be an existing date in the form YYYY-MM-DD", name)
    );
  }
  if (!is_in_clock_range(*time)) {
    return http::invalid_parameter(
      std::format(
        "{} must be from {:%Y-%m-%d} to {:%Y-%m-%d}", name,
        std::chrono::floor<days>(kClockBegin),
        std::chrono::floor<days>(kClockEnd) - days{1}
      )
    );
  }
  return std::chrono::floor<days>(*time);
}

}  // namespace ghost::admin
