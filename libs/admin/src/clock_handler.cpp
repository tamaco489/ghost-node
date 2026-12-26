#include "ghost/admin/clock_handler.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>

#include "date_time.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "settings_json.hpp"

namespace ghost::admin {
namespace {

// 1 回に進められる秒数。365 日の 10 年分
constexpr std::int64_t kMaxAdvanceSeconds = 315'360'000;

// 次の 3 つは、mode に合う項目を読んで、clock を変える。
// 知らない項目があれば、変えない。
http::Response set_fixed(sim::AdjustableClock& clock, http::JsonBody& body) {
  const std::string now = body.required_string("now");
  if (const std::optional<http::Error> error =
        body.finish(http::UnknownFields::kReject)) {
    return http::error_response(*error);
  }
  const std::variant<sim::Clock::TimePoint, http::Error> time =
    parse_date_time("now", now);
  if (const auto* error = std::get_if<http::Error>(&time)) {
    return http::error_response(*error);
  }
  clock.set_fixed(std::get<sim::Clock::TimePoint>(time));
  return http::json_response(200, clock_json(clock));
}

http::Response advance(sim::AdjustableClock& clock, http::JsonBody& body) {
  const std::chrono::seconds seconds{
    body.required_integer("advance_seconds", 0, kMaxAdvanceSeconds)
  };
  if (const std::optional<http::Error> error =
        body.finish(http::UnknownFields::kReject)) {
    return http::error_response(*error);
  }
  // 時刻を変える処理はループのスレッドだけで動く。
  // そのため、確かめてから進めるまでに、ほかの変更は挟まらない
  if (!is_in_clock_range(clock.now() + seconds)) {
    return http::error_response(
      http::invalid_parameter(
        "advance_seconds must keep the clock " + clock_range_text()
      )
    );
  }
  clock.advance(seconds);
  return http::json_response(200, clock_json(clock));
}

http::Response use_real(sim::AdjustableClock& clock, http::JsonBody& body) {
  if (const std::optional<http::Error> error =
        body.finish(http::UnknownFields::kReject)) {
    return http::error_response(*error);
  }
  clock.use_real();
  return http::json_response(200, clock_json(clock));
}

server::Step change_clock(
  sim::AdjustableClock& clock,
  const server::ExchangePtr& exchange
) {
  http::JsonBody body(exchange->request.body);
  const std::string mode = body.required_string("mode");
  // mode に合わない項目は読まないので、知らない項目として断る
  if (mode == "fixed") {
    return set_fixed(clock, body);
  }
  if (mode == "offset") {
    return advance(clock, body);
  }
  if (mode == "real") {
    return use_real(clock, body);
  }
  // どの項目が要るか分からないので、知らない項目は断らない
  const std::optional<http::Error> error =
    body.finish(http::UnknownFields::kIgnore);
  return http::error_response(error.value_or(
    http::invalid_parameter(R"(mode must be "fixed", "offset", or "real")")
  ));
}

}  // namespace

server::Handler clock_handler(sim::AdjustableClock& clock) {
  return [&clock](const server::ExchangePtr& exchange) {
    return change_clock(clock, exchange);
  };
}

}  // namespace ghost::admin
