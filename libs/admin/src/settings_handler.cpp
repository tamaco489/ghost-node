#include "ghost/admin/settings_handler.hpp"

#include <nlohmann/json.hpp>

#include "ghost/http/json_response.hpp"
#include "settings_json.hpp"

namespace ghost::admin {
namespace {

http::Response read_settings(const sim::AdjustableClock& clock,
                             const sim::Random& random,
                             const sim::Injection& injection) {
  // 障害と遅延は、同じ塊から読む。
  // fail_next だけは塊の外にあり、読む間に減ることがある
  const auto settings = injection.settings();
  nlohmann::json faults = nlohmann::json::array();
  for (const auto& target : settings->targets) {
    faults.push_back(fault_json(injection, *settings, target.first));
  }
  nlohmann::json latencies = nlohmann::json::array();
  for (const auto& [endpoint, current] : settings->endpoints) {
    const sim::EndpointSpec* const spec = injection.find_endpoint(endpoint);
    if (spec != nullptr && current != spec->defaults) {
      latencies.push_back(latency_json(injection, *settings, endpoint));
    }
  }
  return http::json_response(200, {{"clock", clock_json(clock)},
                                   {"seed", random.seed()},
                                   {"faults", faults},
                                   {"latencies", latencies}});
}

}  // namespace

server::Handler settings_handler(const sim::AdjustableClock& clock,
                                 const sim::Random& random,
                                 const sim::Injection& injection) {
  return [&clock, &random,
          &injection](const server::ExchangePtr& /*exchange*/) -> server::Step {
    return read_settings(clock, random, injection);
  };
}

}  // namespace ghost::admin
