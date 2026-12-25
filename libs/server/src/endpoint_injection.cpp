#include "ghost/server/endpoint_injection.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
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
  return take_call(kDatabaseTarget);
}

sim::CallDecision EndpointInjection::take_call(std::string_view target) {
  if (called_.contains(target)) {
    throw std::logic_error(
        "呼び出し先の障害は、1 件のリクエストで 1 つにつき 1 回だけ引ける");
  }
  // 一覧にない target なら、覚える前に例外が出る
  const sim::CallDecision decision = injection_.decide_call(*settings_, target);
  called_.emplace(target);
  if (decision.result != sim::CallResult::kSuccess) {
    failed_calls_.push_back(
        {.target = std::string(target), .result = decision.result});
  }
  return decision;
}

bool EndpointInjection::has_database_error() const {
  return std::ranges::any_of(failed_calls_, [](const FailedCall& failed) {
    return failed.target == kDatabaseTarget &&
           failed.result == sim::CallResult::kError;
  });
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
  return take_call(kDatabaseTarget);
}

sim::CallDecision Exchange::take_call(std::string_view target) const {
  return injection
             ? injection->take_call(target)
             : sim::CallDecision{.result = sim::CallResult::kSuccess,
                                 .delay = std::chrono::milliseconds::zero()};
}

}  // namespace ghost::server
