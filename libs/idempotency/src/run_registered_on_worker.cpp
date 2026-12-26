#include "ghost/idempotency/run_registered_on_worker.hpp"

#include <utility>
#include <variant>

namespace ghost::idempotency {

server::Step run_registered_on_worker(server::WorkerGroup group,
                                      Attempt attempt, sim::CallDecision fault,
                                      Work work) {
  return server::on_worker(
      group,
      [attempt = std::move(attempt), fault,
       work = std::move(work)](db::Connection& connection) {
        return run_registered(connection, attempt,
                              [&](db::Transaction& transaction)
                                  -> std::variant<http::Response, http::Error> {
                                // run_registered
                                // の中で失敗にする。外で返すと、キーが残る
                                if (fault.result != sim::CallResult::kSuccess) {
                                  return http::internal_error();
                                }
                                return work(transaction);
                              });
      },
      [](const std::variant<http::Response, http::Error>& result)
          -> server::Step {
        if (const auto* error = std::get_if<http::Error>(&result)) {
          return http::error_response(*error);
        }
        return std::get<http::Response>(result);
      });
}

}  // namespace ghost::idempotency
