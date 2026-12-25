#include "endpoints.hpp"

namespace ghost::app {

sim::Injection::EndpointSpecs endpoint_specs() {
  return {
      // 既定では何も注入しない。遅延の上限は sim::kMaxDelay
      {"GET /v1/health", {}},
  };
}

}  // namespace ghost::app
