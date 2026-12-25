#include "ghost/admin/fault_handler.hpp"

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::admin {
namespace {

using std::chrono::milliseconds;

constexpr std::int64_t kMaxFailNext = 1'000'000'000;

struct FaultUpdate {
  std::string target;
  sim::TargetChange change;
};

std::variant<FaultUpdate, http::Error> parse_update(const std::string& text) {
  http::JsonBody body(text);
  FaultUpdate update;
  update.target = body.required_string("target");
  bool is_reversed = false;
  body.optional_object("latency_ms", http::UnknownFields::kReject,
                       [&update, &is_reversed](http::JsonBody& latency) {
                         const auto min_ms = latency.required_integer(
                             "min", 0, sim::kMaxDelay.count());
                         const auto max_ms = latency.required_integer(
                             "max", 0, sim::kMaxDelay.count());
                         is_reversed = min_ms > max_ms;
                         update.change.min_delay = milliseconds{min_ms};
                         update.change.max_delay = milliseconds{max_ms};
                       });
  update.change.error_rate = body.optional_number("error_rate", 0.0, 1.0);
  update.change.timeout_rate = body.optional_number("timeout_rate", 0.0, 1.0);
  update.change.fail_next = body.optional_integer("fail_next", 0, kMaxFailNext);
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  if (is_reversed) {
    return http::invalid_parameter(
        "latency_ms: min must not be greater than max");
  }
  return update;
}

// 一覧にある呼び出し先の名前を、`, ` でつなぐ。
std::string join_targets(const sim::Injection& injection) {
  std::string names;
  const auto settings = injection.settings();
  for (const auto& [name, target] : settings->targets) {
    names += (names.empty() ? "" : ", ") + name;
  }
  return names;
}

http::Response change_faults(sim::Injection& injection,
                             const server::ExchangePtr& exchange) {
  const auto parsed = parse_update(exchange->request.body);
  if (const auto* error = std::get_if<http::Error>(&parsed)) {
    return http::error_response(*error);
  }
  const auto& [name, change] = std::get<FaultUpdate>(parsed);
  const sim::TargetSpec* const spec = injection.find_target(name);
  if (spec == nullptr) {
    return http::error_response(http::invalid_parameter(
        "target must be one of " + join_targets(injection)));
  }
  if (change.timeout_rate && !spec->timeout) {
    return http::error_response(
        http::invalid_parameter("timeout_rate is not supported for " + name));
  }
  // ほかの誤りは、ここまでに断っている。省いた率は今の値と足すので、変えて
  // みるまで分からない
  if (injection.change_target(name, change) != sim::ChangeResult::kChanged) {
    return http::error_response(http::invalid_parameter(
        "the sum of error_rate and timeout_rate must be at most 1"));
  }

  const auto settings = injection.settings();
  const sim::TargetSettings& current = settings->targets.at(name);
  return http::json_response(200, {{"target", name},
                                   {"latency_ms",
                                    {{"min", current.min_delay.count()},
                                     {"max", current.max_delay.count()}}},
                                   {"error_rate", current.error_rate},
                                   {"timeout_rate", current.timeout_rate},
                                   {"fail_next", injection.fail_next(name)}});
}

}  // namespace

server::Handler fault_handler(sim::Injection& injection) {
  return [&injection](const server::ExchangePtr& exchange) {
    return change_faults(injection, exchange);
  };
}

}  // namespace ghost::admin
