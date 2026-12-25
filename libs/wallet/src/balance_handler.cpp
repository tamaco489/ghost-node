#include "ghost/wallet/balance_handler.hpp"

#include <nlohmann/json.hpp>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::wallet {

server::Handler balance_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [](db::Transaction& transaction, const auth::Authenticated& caller)
            -> std::variant<Balance, http::Error> {
          return read_balance(transaction, caller.user_id);
        },
        [exchange](const Balance& balance) {
          return server::Wait{
              .delay = exchange->take_delay(), .next = [balance] {
                return http::json_response(200, to_json(balance));
              }};
        });
  };
}

}  // namespace ghost::wallet
