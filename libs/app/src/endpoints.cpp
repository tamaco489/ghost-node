#include "endpoints.hpp"

#include <chrono>

namespace ghost::app {

using std::chrono::milliseconds;

sim::Injection::EndpointSpecs endpoint_specs() {
  return {
      // 値のないものは、既定では何も注入しない。遅延の上限は sim::kMaxDelay
      {"GET /v1/health", {}},
      {"GET /v1/master/version", {}},
      {"GET /v1/master/items", {}},
      {"GET /v1/master/items/{item_id}", {}},
      {"GET /v1/master/quests", {}},
      {"GET /v1/users/me", {}},
      // 後ろのページほど遅くする。件数にはページ番号を渡す
      {"GET /v1/users/me/histories",
       {.defaults = {.min_delay = milliseconds{5},
                     .max_delay = milliseconds{5},
                     .delay_per_unit = milliseconds{2}},
        .unit_delay_limit = milliseconds{500}}},
      {"GET /v1/users/me/inventory", {}},
      {"POST /v1/auth/token/refresh", {}},
  };
}

}  // namespace ghost::app
