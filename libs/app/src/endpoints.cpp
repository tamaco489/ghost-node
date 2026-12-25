#include "endpoints.hpp"

#include <chrono>

namespace ghost::app {

using std::chrono::milliseconds;

sim::Injection::EndpointSpecs endpoint_specs() {
  return {
      // {} は、既定では何も注入しない。遅延の上限は sim::kMaxDelay
      {"GET /v1/health", {}},
      {"GET /v1/master/version", {}},
      {"GET /v1/master/items", {}},
      {"GET /v1/master/items/{item_id}", {}},
      {"GET /v1/master/quests", {}},
      {"GET /v1/notices", {}},
      {"GET /v1/events", {}},
      {"GET /v1/users/me", {}},
      {"POST /v1/auth/token/refresh", {}},
      // 在庫の行をロックしたまま待つ。16 本のワーカーが 1 つの行に並んでも、
      // ロックを待つ上限 (lock_timeout) の 5 秒に収まる長さまでにする
      {"POST /v1/limited-items/{limited_item_id}/reservations",
       {.defaults = {.min_delay = milliseconds{10},
                     .max_delay = milliseconds{10}},
        .delay_limit = milliseconds{200}}},
      // イベントの行をロックしたまま待つ。上限の理由は予約と同じ
      {"POST /v1/rankings/{event_id}/scores",
       {.defaults = {.min_delay = milliseconds{3},
                     .max_delay = milliseconds{3}},
        .delay_limit = milliseconds{200}}},
      {"GET /v1/rankings/{event_id}/me",
       {.defaults = {.min_delay = milliseconds{20},
                     .max_delay = milliseconds{50}}}},
  };
}

}  // namespace ghost::app
