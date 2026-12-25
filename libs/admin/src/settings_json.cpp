#include "settings_json.hpp"

#include <stdexcept>
#include <string>

#include "ghost/sim/clock.hpp"

namespace ghost::admin {
namespace {

const char* mode_name(sim::AdjustableClock::Mode mode) {
  switch (mode) {
    case sim::AdjustableClock::Mode::kReal:
      return "real";
    case sim::AdjustableClock::Mode::kFixed:
      return "fixed";
    case sim::AdjustableClock::Mode::kOffset:
      return "offset";
  }
  throw std::logic_error("時刻の動き方が一覧にない");
}

}  // namespace

nlohmann::json clock_json(const sim::AdjustableClock& clock) {
  const auto reading = clock.read();
  return {{"mode", mode_name(reading.mode)},
          {"now", sim::to_utc_text(reading.now)}};
}

nlohmann::json fault_json(const sim::Injection& injection,
                          const sim::InjectionSettings& settings,
                          const std::string& target) {
  const sim::TargetSettings& current = settings.targets.at(target);
  return {{"target", target},
          {"latency_ms",
           {{"min", current.min_delay.count()},
            {"max", current.max_delay.count()}}},
          {"error_rate", current.error_rate},
          {"timeout_rate", current.timeout_rate},
          {"fail_next", injection.fail_next(target)}};
}

nlohmann::json latency_json(const sim::Injection& injection,
                            const sim::InjectionSettings& settings,
                            const std::string& endpoint) {
  const sim::EndpointSettings& current = settings.endpoints.at(endpoint);
  nlohmann::json state = {{"endpoint", endpoint},
                          {"min_ms", current.min_delay.count()},
                          {"max_ms", current.max_delay.count()},
                          {"per_unit_ms", nullptr},
                          {"reset_rate", current.reset_rate}};
  const sim::EndpointSpec* const spec = injection.find_endpoint(endpoint);
  if (spec == nullptr) {
    throw std::invalid_argument("一覧にないエンドポイント: " + endpoint);
  }
  if (spec->unit_delay_limit) {
    state["per_unit_ms"] = current.delay_per_unit.count();
  }
  return state;
}

}  // namespace ghost::admin
