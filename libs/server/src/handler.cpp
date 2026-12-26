#include "ghost/server/handler.hpp"

#include <chrono>
#include <cstdint>
#include <string_view>

#include "ghost/server/endpoint_injection.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::server {

std::chrono::milliseconds Exchange::take_delay(std::int64_t units) const {
  return injection ? injection->take_delay(units)
                   : std::chrono::milliseconds::zero();
}

sim::CallDecision Exchange::take_database_fault() const {
  return take_call(kDatabaseTarget);
}

sim::CallDecision Exchange::take_call(std::string_view target) const {
  return injection ? injection->take_call(target)
                   : sim::CallDecision{
                       .result = sim::CallResult::kSuccess,
                       .delay = std::chrono::milliseconds::zero()
                     };
}

}  // namespace ghost::server
