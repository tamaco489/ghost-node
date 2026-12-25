#include "ghost/quest/progress_list.hpp"

#include <nlohmann/json.hpp>
#include <optional>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/quest/progress.hpp"

namespace ghost::quest {
namespace {

http::Response to_response(const std::optional<Progress>& progress) {
  nlohmann::json data = nlohmann::json::array();
  if (progress) {
    data.push_back(to_json(*progress));
  }
  return http::json_response(200, {{"data", std::move(data)}});
}

}  // namespace

server::Handler progress_list_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [](db::Transaction& transaction, const auth::Authenticated& caller)
            -> std::variant<std::optional<Progress>, http::Error> {
          return read_progress(transaction, caller.user_id);
        },
        [exchange](const std::optional<Progress>& progress) {
          return server::Wait{
              .delay = exchange->take_delay(),
              .next = [progress] { return to_response(progress); }};
        });
  };
}

}  // namespace ghost::quest
