#include "ghost/inventory/discard.hpp"

#include <cstdint>
#include <stdexcept>
#include <utility>
#include <variant>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/id.hpp"
#include "ghost/inventory/slots.hpp"

namespace ghost::inventory {
namespace {

// 確定したあとの応答。404 も遅延を待ってから返すので、work の失敗ではなく、値と
// して渡す
using Outcome = std::variant<http::Response, http::Error>;

// user_id のユーザーの枠を、数量ごと消す。消したら true、枠がなければ false を
// 返す。
bool delete_slot(db::Transaction& transaction, std::int64_t user_id,
                 std::int64_t item_uid) {
  const db::Result deleted = transaction.execute(
      "DELETE FROM inventories WHERE item_uid = $1 AND user_id = $2",
      {item_uid, user_id});
  return deleted.affected_rows == 1;
}

Outcome discard(db::Transaction& transaction, std::int64_t user_id,
                std::int64_t item_uid) {
  if (!auth::lock_user(transaction, user_id)) {
    throw std::runtime_error("枠を捨てるユーザーが users にいない");
  }
  if (!delete_slot(transaction, user_id, item_uid)) {
    return http::error_response(slot_not_found(item_uid));
  }
  return http::Response{.status = 204};
}

}  // namespace

server::Handler discard_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/)
            -> std::variant<std::int64_t, http::Error> {
          const auto item_uid =
              http::parse_id(exchange->parameters.at("item_uid"));
          if (!item_uid) {
            return http::invalid_id("item_uid");
          }
          return *item_uid;
        },
        [](db::Transaction& transaction, const auth::Authenticated& caller,
           std::int64_t item_uid) {
          return discard(transaction, caller.user_id, item_uid);
        },
        [exchange](http::Response response) {
          return server::Wait{
              .delay = exchange->take_delay(),
              .next = [response = std::move(response)] { return response; }};
        });
  };
}

}  // namespace ghost::inventory
