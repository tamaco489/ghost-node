#include "ghost/shop/paid_currency_handler.hpp"

#include <nlohmann/json.hpp>
#include <string_view>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/idempotency/idempotency.hpp"
#include "ghost/shop/paid_currency.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::shop {
namespace {

constexpr std::string_view kPaymentTarget = "payment";

// 決済代行を呼ぶ前の確認を通り、キーを登録したもの。
struct Payment {
  idempotency::Attempt attempt;
  Purchase purchase;
};

// 新しい購入か、同じキーの前回の応答。
using Started = std::variant<Payment, http::Response>;

using Finished = std::variant<http::Response, http::Error>;

http::Error payment_error(sim::CallResult result) {
  if (result == sim::CallResult::kTimeout) {
    return {.status = 504,
            .code = "payment_gateway_timeout",
            .message = "payment gateway did not respond in time"};
  }
  return {.status = 502,
          .code = "payment_gateway_error",
          .message = "payment gateway returned an error"};
}

// キーを登録し、商品を確かめる。Error を返すと、確定されず、登録も残らない。
std::variant<Started, http::Error> start(db::Transaction& transaction,
                                         const server::Exchange& exchange,
                                         const auth::Authenticated& caller,
                                         const Order& order,
                                         const Products& products) {
  auto registered = idempotency::register_key(
      transaction, caller.user_id, order.idempotency_key, exchange, caller.now);
  if (auto* error = std::get_if<http::Error>(&registered)) {
    return std::move(*error);
  }
  auto& registration = std::get<idempotency::Registration>(registered);
  if (auto* previous = std::get_if<http::Response>(&registration)) {
    return Started(std::move(*previous));
  }
  const auto paid_gems = products.find_paid_gems(order.product_id);
  if (!paid_gems) {
    return http::Error{.status = 404,
                       .code = "product_not_found",
                       .message = "product was not found"};
  }
  return Started(Payment{
      .attempt = std::get<idempotency::Attempt>(std::move(registration)),
      .purchase = {.user_id = caller.user_id,
                   .product_id = order.product_id,
                   .paid_gems = *paid_gems}});
}

// 登録したキーを消してから、error を返す。
server::Step cancel(const idempotency::Attempt& attempt,
                    const http::Error& error) {
  return server::on_worker(
      server::WorkerGroup::kGeneral,
      [attempt](db::Connection& connection) {
        idempotency::release(connection, attempt);
        return std::monostate{};
      },
      [error](std::monostate /*unused*/) {
        return http::error_response(error);
      });
}

Finished grant(db::Transaction& transaction, const Purchase& purchase,
               const sim::Clock& clock) {
  const auto granted = grant_purchase(transaction, purchase, clock);
  if (const auto* error = std::get_if<http::Error>(&granted)) {
    return *error;
  }
  const auto& [purchase_id, balance] = std::get<GrantedPurchase>(granted);
  return http::json_response(200, {{"purchase_id", purchase_id},
                                   {"product_id", purchase.product_id},
                                   {"granted_paid_gems", purchase.paid_gems},
                                   {"wallet", wallet::to_json(balance)}});
}

// 決済代行の応答が届いたあとの処理。
server::Step finish(const server::ExchangePtr& exchange, const Payment& payment,
                    sim::CallResult result, const sim::Clock& clock) {
  if (result != sim::CallResult::kSuccess) {
    return cancel(payment.attempt, payment_error(result));
  }
  const auto fault = exchange->take_database_fault();
  return server::Wait{
      .delay = fault.delay, .next = [payment, fault, &clock]() -> server::Step {
        return server::on_worker(
            server::WorkerGroup::kGeneral,
            [payment, fault, &clock](db::Connection& connection) {
              return idempotency::run_registered(
                  connection, payment.attempt,
                  [&payment, &fault,
                   &clock](db::Transaction& transaction) -> Finished {
                    if (fault.result != sim::CallResult::kSuccess) {
                      return http::internal_error();
                    }
                    return grant(transaction, payment.purchase, clock);
                  });
            },
            [](const Finished& finished) {
              if (const auto* error = std::get_if<http::Error>(&finished)) {
                return http::error_response(*error);
              }
              return std::get<http::Response>(finished);
            });
      }};
}

}  // namespace

server::Handler paid_currency_handler(const Products& products,
                                      const sim::Clock& clock) {
  return
      [&products, &clock](const server::ExchangePtr& exchange) -> server::Step {
        return auth::on_authenticated_precheck(
            server::WorkerGroup::kGeneral, exchange, clock,
            [exchange](const auth::Authenticated& /*caller*/) {
              return parse_order(exchange->request);
            },
            [&products, exchange](db::Transaction& transaction,
                                  const auth::Authenticated& caller,
                                  const Order& order) {
              return start(transaction, *exchange, caller, order, products);
            },
            [exchange, &clock](Started started) -> server::Step {
              if (auto* previous = std::get_if<http::Response>(&started)) {
                return std::move(*previous);
              }
              const auto call = exchange->take_call(kPaymentTarget);
              return server::Wait{
                  .delay = call.delay + exchange->take_delay(),
                  .next = [exchange, &clock, result = call.result,
                           payment = std::get<Payment>(std::move(started))] {
                    return finish(exchange, payment, result, clock);
                  }};
            });
      };
}

}  // namespace ghost::shop
