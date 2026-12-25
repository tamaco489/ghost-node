#include "health.hpp"

#include <nlohmann/json.hpp>

#include "ghost/http/json_response.hpp"

namespace ghost::app {

server::Step health(const server::ExchangePtr& exchange) {
  return server::Wait{.delay = exchange->take_delay(), .next = [] {
                        return http::json_response(200, {{"status", "ok"}});
                      }};
}

}  // namespace ghost::app
