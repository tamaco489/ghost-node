#include "ghost/server/endpoint_injection.hpp"

#include <stdexcept>
#include <utility>

#include "ghost/server/handler.hpp"

namespace ghost::server {

EndpointInjection::EndpointInjection(sim::Injection& injection,
                                     std::string endpoint)
    : injection_(injection),
      settings_(injection.settings()),
      endpoint_(std::move(endpoint)) {}

std::chrono::milliseconds EndpointInjection::take_delay(std::int64_t units) {
  if (reset_) {
    throw std::logic_error("遅延は、1 件のリクエストで 1 回だけ受け取れる");
  }
  return decide(units).delay;
}

bool EndpointInjection::is_reset() {
  return reset_ ? *reset_ : decide(0).reset;
}

sim::CallDecision EndpointInjection::take_database_fault() {
  if (database_) {
    throw std::logic_error("DB の障害は、1 件のリクエストで 1 回だけ引ける");
  }
  const sim::CallDecision decision =
      injection_.decide_call(*settings_, kDatabaseTarget);
  database_ = decision.result;
  return decision;
}

bool EndpointInjection::has_database_error() const {
  return database_ == sim::CallResult::kError;
}

sim::EndpointDecision EndpointInjection::decide(std::int64_t units) {
  // units が負なら、引く前に例外が出る
  const sim::EndpointDecision decision =
      injection_.decide_endpoint(*settings_, endpoint_, units);
  reset_ = decision.reset;
  return decision;
}

std::chrono::milliseconds Exchange::take_delay(std::int64_t units) const {
  return injection ? injection->take_delay(units)
                   : std::chrono::milliseconds::zero();
}

sim::CallDecision Exchange::take_database_fault() const {
  return injection
             ? injection->take_database_fault()
             : sim::CallDecision{.result = sim::CallResult::kSuccess,
                                 .delay = std::chrono::milliseconds::zero()};
}

}  // namespace ghost::server
