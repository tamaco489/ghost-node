#include "ghost/admin/latency_handler.hpp"

#include <chrono>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::admin {
namespace {

using std::chrono::milliseconds;

// どのエンドポイントかによって決まる誤りを調べる。
std::optional<http::Error> find_error(const std::string& endpoint,
                                      const sim::EndpointSpec* spec,
                                      const sim::EndpointChange& change) {
  if (spec == nullptr) {
    return http::Error{
        .status = 404,
        .code = "endpoint_not_found",
        .message =
            "endpoint must be the method and path of an endpoint on the "
            "load port, such as GET /v1/health"};
  }
  if (change.max_delay > spec->delay_limit) {
    return http::invalid_parameter("max_ms must be at most " +
                                   std::to_string(spec->delay_limit.count()) +
                                   " for " + endpoint);
  }
  if (change.delay_per_unit && !spec->unit_delay_limit) {
    return http::invalid_parameter("per_unit_ms is not supported for " +
                                   endpoint);
  }
  return std::nullopt;
}

server::Step change_latency(sim::Injection& injection,
                            const server::ExchangePtr& exchange) {
  http::JsonBody body(exchange->request.body);
  const auto endpoint = body.required_string("endpoint");
  const auto min_ms =
      body.required_integer("min_ms", 0, sim::kMaxDelay.count());
  const auto max_ms =
      body.required_integer("max_ms", 0, sim::kMaxDelay.count());
  const auto per_unit_ms =
      body.optional_integer("per_unit_ms", 0, sim::kMaxDelayPerUnit.count());
  const auto reset_rate = body.optional_number("reset_rate", 0.0, 1.0);
  if (const auto error = body.finish(http::UnknownFields::kReject)) {
    return http::error_response(*error);
  }
  if (min_ms > max_ms) {
    return http::error_response(
        http::invalid_parameter("min_ms must not be greater than max_ms"));
  }

  sim::EndpointChange change{.min_delay = milliseconds{min_ms},
                             .max_delay = milliseconds{max_ms},
                             .reset_rate = reset_rate};
  if (per_unit_ms) {
    change.delay_per_unit = milliseconds{*per_unit_ms};
  }
  const sim::EndpointSpec* const spec = injection.find_endpoint(endpoint);
  if (const auto error = find_error(endpoint, spec, change)) {
    return http::error_response(*error);
  }
  if (injection.change_endpoint(endpoint, change) !=
      sim::ChangeResult::kChanged) {
    throw std::logic_error("確かめたはずの遅延の設定が断られた");
  }

  const auto settings = injection.settings();
  const sim::EndpointSettings& current = settings->endpoints.at(endpoint);
  nlohmann::json state = {{"endpoint", endpoint},
                          {"min_ms", current.min_delay.count()},
                          {"max_ms", current.max_delay.count()},
                          {"per_unit_ms", nullptr},
                          {"reset_rate", current.reset_rate}};
  if (spec->unit_delay_limit) {
    state["per_unit_ms"] = current.delay_per_unit.count();
  }
  return http::json_response(200, state);
}

}  // namespace

server::Handler latency_handler(sim::Injection& injection) {
  return [&injection](const server::ExchangePtr& exchange) {
    return change_latency(injection, exchange);
  };
}

}  // namespace ghost::admin
