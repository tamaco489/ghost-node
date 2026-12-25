#include "endpoints.hpp"

namespace ghost::app {

sim::Injection::EndpointSpecs endpoint_specs() {
  return {
      // 既定では何も注入しない。遅延の上限は sim::kMaxDelay
      {"GET /v1/health", {}},
      {"GET /v1/master/version", {}},
      {"GET /v1/master/items", {}},
      {"GET /v1/master/items/{item_id}", {}},
      {"GET /v1/master/quests", {}},
      {"GET /v1/users/me", {}},
      {"GET /v1/users/me/wallet", {}},
      {"GET /v1/users/me/stamina", {}},
      {"POST /v1/auth/token/refresh", {}},
  };
}

}  // namespace ghost::app
