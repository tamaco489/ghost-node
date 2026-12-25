#include "ghost/shop/receipt_handler.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string_view>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/shop/receipt.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::shop {
namespace {

constexpr std::string_view kStoreTarget = "store";

// ストアを呼ぶ前の確認を通ったもの。
struct Verification {
  std::int64_t user_id;
  Receipt receipt;
};

using Granted = std::variant<wallet::Balance, http::Error>;

http::Response to_response(const Receipt& receipt, const Granted& granted) {
  if (const auto* error = std::get_if<http::Error>(&granted)) {
    return http::error_response(*error);
  }
  return http::json_response(
      200, {{"product_id", receipt.product_id},
            {"granted_paid_gems", receipt.paid_gems},
            {"wallet", wallet::to_json(std::get<wallet::Balance>(granted))}});
}

// ストアの応答が届いたあとの処理。
server::Step finish(const server::ExchangePtr& exchange,
                    const Verification& verification, sim::CallResult result,
                    const sim::Clock& clock) {
  if (result != sim::CallResult::kSuccess) {
    return http::error_response({.status = 503,
                                 .code = "store_unavailable",
                                 .message = "the store did not respond"});
  }
  const auto fault = exchange->take_database_fault();
  return server::Wait{
      .delay = fault.delay,
      .next = [verification, fault, &clock]() -> server::Step {
        return server::on_worker(
            server::WorkerGroup::kGeneral,
            [verification, fault,
             &clock](db::Connection& connection) -> Granted {
              if (fault.result != sim::CallResult::kSuccess) {
                return http::internal_error();
              }
              const auto transaction = connection.begin();
              auto granted = use_receipt(*transaction, verification.user_id,
                                         verification.receipt, clock);
              if (std::holds_alternative<wallet::Balance>(granted)) {
                transaction->commit();
              }
              return granted;
            },
            [receipt = verification.receipt](const Granted& granted) {
              return to_response(receipt, granted);
            });
      }};
}

}  // namespace

server::Handler receipt_handler(const Products& products,
                                const sim::Clock& clock) {
  return [&products,
          &clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_precheck(
        server::WorkerGroup::kGeneral, exchange, clock,
        [&products, exchange](const auth::Authenticated& /*caller*/) {
          return parse_receipt(exchange->request.body, products);
        },
        [](db::Transaction& transaction, const auth::Authenticated& caller,
           const Receipt& receipt) -> std::variant<Verification, http::Error> {
          if (auto error = find_used(transaction, receipt)) {
            return *std::move(error);
          }
          return Verification{.user_id = caller.user_id, .receipt = receipt};
        },
        [exchange, &clock](Verification verification) {
          const auto call = exchange->take_call(kStoreTarget);
          return server::Wait{.delay = call.delay + exchange->take_delay(),
                              .next = [exchange, &clock, result = call.result,
                                       verification = std::move(verification)] {
                                return finish(exchange, verification, result,
                                              clock);
                              }};
        });
  };
}

}  // namespace ghost::shop
