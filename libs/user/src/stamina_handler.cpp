#include "ghost/user/stamina_handler.hpp"

#include <nlohmann/json.hpp>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/user/stamina.hpp"
#include "ghost/user/stamina_store.hpp"

namespace ghost::user {
server::Handler stamina_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [](db::Transaction& transaction, const auth::Authenticated& caller)
            -> std::variant<Stamina, http::Error> {
          return stamina_at(read_stamina(transaction, caller.user_id),
                            caller.now);
        },
        [exchange](const Stamina& stamina) {
          return server::Wait{
              .delay = exchange->take_delay(), .next = [stamina] {
                return http::json_response(200, to_json(stamina));
              }};
        });
  };
}

}  // namespace ghost::user
