#include "ghost/admin/clock_handler.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::admin {
namespace {

// 1 回に進められる秒数。365 日の 10 年分
constexpr std::int64_t kMaxAdvanceSeconds = 315'360'000;

bool is_settable(sim::Clock::TimePoint time) {
  return time >= kClockBegin && time < kClockEnd;
}

std::string range_text() {
  return "from " + sim::to_utc_text(kClockBegin) + " to " +
         sim::to_utc_text(kClockEnd - sim::Clock::TimePoint::duration{1});
}

http::Response invalid(const std::string& message) {
  return http::error_response(http::invalid_parameter(message));
}

http::Response set_fixed(sim::AdjustableClock& clock, const std::string& now) {
  const auto time = sim::parse_rfc3339(now);
  if (!time) {
    return invalid(
        "now must be an existing RFC 3339 date-time with a time offset, such "
        "as 2026-12-24T12:00:00+09:00");
  }
  if (!is_settable(*time)) {
    return invalid("now must be " + range_text());
  }
  clock.set_fixed(*time);
  return http::json_response(
      200, {{"mode", "fixed"}, {"now", sim::to_utc_text(clock.now())}});
}

http::Response advance(sim::AdjustableClock& clock,
                       std::chrono::seconds seconds) {
  // 時刻を変える処理はループのスレッドだけで動くので、確かめてから進めるまでに
  // ほかの変更は挟まらない
  if (!is_settable(clock.now() + seconds)) {
    return invalid("advance_seconds must keep the clock " + range_text());
  }
  clock.advance(seconds);
  return http::json_response(
      200, {{"mode", "offset"}, {"now", sim::to_utc_text(clock.now())}});
}

server::Step change_clock(sim::AdjustableClock& clock,
                          const server::ExchangePtr& exchange) {
  http::JsonBody body(exchange->request.body);
  const auto mode = body.required_string("mode");
  // mode に合わない項目は読まないので、知らない項目として断る
  std::string now;
  std::chrono::seconds seconds{0};
  if (mode == "fixed") {
    now = body.required_string("now");
  } else if (mode == "offset") {
    seconds = std::chrono::seconds{
        body.required_integer("advance_seconds", 0, kMaxAdvanceSeconds)};
  } else if (mode != "real") {
    const auto error = body.finish(http::UnknownFields::kIgnore);
    return http::error_response(error.value_or(http::invalid_parameter(
        R"(mode must be "fixed", "offset", or "real")")));
  }
  if (const auto error = body.finish(http::UnknownFields::kReject)) {
    return http::error_response(*error);
  }

  if (mode == "fixed") {
    return set_fixed(clock, now);
  }
  if (mode == "offset") {
    return advance(clock, seconds);
  }
  clock.use_real();
  return http::json_response(
      200, {{"mode", "real"}, {"now", sim::to_utc_text(clock.now())}});
}

}  // namespace

server::Handler clock_handler(sim::AdjustableClock& clock) {
  return [&clock](const server::ExchangePtr& exchange) {
    return change_clock(clock, exchange);
  };
}

}  // namespace ghost::admin
