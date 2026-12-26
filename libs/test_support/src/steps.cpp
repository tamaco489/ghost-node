#include "ghost/test_support/steps.hpp"

#include <stdexcept>
#include <utility>
#include <variant>

namespace ghost::test_support {

http::Response run_steps(server::Step step, db::Connection& connection) {
  while (true) {
    if (auto* response = std::get_if<http::Response>(&step.action)) {
      return std::move(*response);
    }
    if (auto* wait = std::get_if<server::Wait>(&step.action)) {
      step = wait->next();
      continue;
    }
    auto* offload = std::get_if<server::Offload>(&step.action);
    if (offload == nullptr) {
      throw std::logic_error("run_steps は、Suspend を返す処理を進められない");
    }
    step = offload->work(connection)();
  }
}

}  // namespace ghost::test_support
