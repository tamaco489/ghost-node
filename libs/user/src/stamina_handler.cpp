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
namespace {

http::Response to_response(const Stamina& stamina) {
  nlohmann::json next_recover_at = nullptr;
  if (stamina.next_recover_at) {
    next_recover_at = sim::to_utc_text(*stamina.next_recover_at);
  }
  return http::json_response(
      200, {{"current", stamina.current},
            {"max", kMaxStamina},
            {"recover_interval_seconds", kStaminaRecoverInterval.count()},
            {"next_recover_at", next_recover_at}});
}

}  // namespace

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
              .delay = exchange->take_delay(),
              .next = [stamina] { return to_response(stamina); }};
        });
  };
}

}  // namespace ghost::user
