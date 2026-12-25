#include "ghost/limited_item/purchase.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "conflict.hpp"
#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/history/history_entry.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/idempotency/idempotency.hpp"
#include "not_found.hpp"

namespace ghost::limited_item {
namespace {

// キーを登録したか、前回の応答が見つかった購入。
struct Registered {
  std::int64_t limited_item_id;
  idempotency::Registration registration;
};

std::variant<std::int64_t, http::Error> parse_limited_item_id(
    const server::Exchange& exchange) {
  const auto id = http::parse_id(exchange.parameters.at("limited_item_id"));
  if (!id) {
    return http::invalid_id("limited_item_id");
  }
  return *id;
}

std::function<void()> wait_injected_delay(server::ExchangePtr exchange) {
  return [exchange = std::move(exchange)] {
    // 1 つの行の取り合いを再現するため、トランザクションを開いたまま、
    // ワーカーのスレッドで待つ
    std::this_thread::sleep_for(exchange->take_delay());
  };
}

http::Response to_response(const Purchase& purchased) {
  return http::json_response(200,
                             {{"limited_item_id", purchased.limited_item_id},
                              {"item", inventory::to_json(purchased.item)},
                              {"wallet", wallet::to_json(purchased.wallet)}});
}

server::Step purchase_without_key(const server::ExchangePtr& exchange,
                                  const master::Items& items,
                                  const sim::Clock& clock) {
  return auth::on_authenticated_worker(
      server::WorkerGroup::kContention, exchange, clock,
      [exchange](const auth::Authenticated& /*caller*/) {
        return parse_limited_item_id(*exchange);
      },
      [exchange, &items, &clock](db::Transaction& transaction,
                                 const auth::Authenticated& caller,
                                 std::int64_t id) {
        return purchase(transaction, items, id, caller.user_id, clock,
                        wait_injected_delay(exchange));
      },
      to_response);
}

server::Step purchase_with_key(const server::ExchangePtr& exchange,
                               const std::string& key,
                               const master::Items& items,
                               const sim::Clock& clock) {
  // キーの登録は一般用のワーカーで行う。競合用のワーカーがすべて在庫の行を
  // 待っていても、再送に前回の応答を返せる
  return auth::on_authenticated_precheck(
      server::WorkerGroup::kGeneral, exchange, clock,
      [exchange](const auth::Authenticated& /*caller*/) {
        return parse_limited_item_id(*exchange);
      },
      [exchange, key](
          db::Transaction& transaction, const auth::Authenticated& caller,
          std::int64_t id) -> std::variant<Registered, http::Error> {
        auto registration = idempotency::register_key(
            transaction, caller.user_id, key, *exchange, caller.now);
        if (auto* error = std::get_if<http::Error>(&registration)) {
          return std::move(*error);
        }
        return Registered{.limited_item_id = id,
                          .registration = std::get<idempotency::Registration>(
                              std::move(registration))};
      },
      [exchange, &items, &clock](Registered registered) -> server::Step {
        if (auto* previous =
                std::get_if<http::Response>(&registered.registration)) {
          return std::move(*previous);
        }
        const auto fault = exchange->take_database_fault();
        return server::Wait{
            .delay = fault.delay,
            .next = [exchange, &items, &clock, fault,
                     id = registered.limited_item_id,
                     attempt = std::get<idempotency::Attempt>(
                         registered.registration)]() -> server::Step {
              return server::on_worker(
                  server::WorkerGroup::kContention,
                  [exchange, &items, &clock, fault, id,
                   attempt](db::Connection& connection) {
                    return idempotency::run_registered(
                        connection, attempt,
                        [&](db::Transaction& transaction)
                            -> std::variant<http::Response, http::Error> {
                          if (fault.result != sim::CallResult::kSuccess) {
                            return http::internal_error();
                          }
                          const auto result =
                              purchase(transaction, items, id, attempt.user_id,
                                       clock, wait_injected_delay(exchange));
                          if (const auto* error =
                                  std::get_if<http::Error>(&result)) {
                            return *error;
                          }
                          return to_response(std::get<Purchase>(result));
                        });
                  },
                  [](const std::variant<http::Response, http::Error>& result)
                      -> server::Step {
                    if (const auto* error = std::get_if<http::Error>(&result)) {
                      return http::error_response(*error);
                    }
                    return std::get<http::Response>(result);
                  });
            }};
      });
}

}  // namespace

std::variant<Purchase, http::Error> purchase(
    db::Transaction& transaction, const master::Items& items, std::int64_t id,
    std::int64_t user_id, const sim::Clock& clock,
    const std::function<void()>& wait_in_lock) {
  // ロックを取る文では、その行だけを読む。予約の表を一緒に読むと、待ったあとに、
  // その表だけ古い値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result stocks = transaction.execute(
      "SELECT price_paid_gems, sale_starts_at, sale_ends_at "
      "FROM limited_item_stocks WHERE limited_item_id = $1 FOR UPDATE",
      {id});
  if (stocks.rows.empty()) {
    return not_found(id);
  }
  wait_in_lock();
  const auto now = clock.now();

  const db::Row& stock = stocks.rows.at(0);
  if (now < stock.at(1).get<db::Timestamp>() ||
      now >= stock.at(2).get<db::Timestamp>()) {
    return conflict("not_on_sale", id, "not on sale");
  }
  // 売るアイテムがマスターになければ NULL になり、読むときに例外になる
  const db::Result reservations = transaction.execute(
      "SELECT reservation.purchased_at, item.item_id "
      "FROM limited_item_reservations AS reservation "
      "LEFT JOIN limited_items AS item "
      "ON item.id = reservation.limited_item_id "
      "WHERE reservation.limited_item_id = $1 AND reservation.user_id = $2",
      {id, user_id});
  if (reservations.rows.empty()) {
    return conflict("not_reserved", id, "not reserved by this user");
  }
  const db::Row& reservation = reservations.rows.at(0);
  if (!reservation.at(0).is_null()) {
    return conflict("already_purchased", id, "already purchased by this user");
  }

  // ロックの順番は、在庫の行、ユーザーの行
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  if (!auth::lock_user(transaction, user_id)) {
    throw std::runtime_error("限定アイテムを買うユーザーが users にいない");
  }
  const auto price = stock.at(0).get<std::int64_t>();
  wallet::Balance balance = wallet::read_balance(transaction, user_id);
  if (balance.paid_gems < price) {
    return http::Error{.status = 422,
                       .code = "insufficient_gems",
                       .message = "the user does not have enough paid gems"};
  }
  const auto item_id = reservation.at(1).get<std::int64_t>();
  const master::Item* item = items.find(item_id);
  if (item == nullptr) {
    throw std::runtime_error("限定アイテムのアイテムが items のマスターにない");
  }

  balance.paid_gems -= price;
  wallet::change_balance(transaction, user_id,
                         {.paid_gems = balance.paid_gems});
  const inventory::Granted granted =
      inventory::grant_item(transaction, user_id, item_id, *item, 1, now);
  transaction.execute(
      "UPDATE limited_item_reservations SET purchased_at = $3 "
      "WHERE limited_item_id = $1 AND user_id = $2",
      {id, user_id, now});
  transaction.execute(
      "UPDATE limited_item_stocks SET sold_count = sold_count + 1 "
      "WHERE limited_item_id = $1",
      {id});
  history::add_entry(
      transaction,
      {.user_id = user_id,
       .type = "limited_item_purchase",
       .summary = "限定アイテム " + std::to_string(id) + " を購入した",
       .created_at = now});
  return Purchase{
      .limited_item_id = id, .item = granted.slots.at(0), .wallet = balance};
}

server::Handler purchase_handler(const master::Items& items,
                                 const sim::Clock& clock) {
  return [&items, &clock](const server::ExchangePtr& exchange) -> server::Step {
    const std::string* key = exchange->request.find_header("Idempotency-Key");
    if (key == nullptr) {
      return purchase_without_key(exchange, items, clock);
    }
    return purchase_with_key(exchange, *key, items, clock);
  };
}

}  // namespace ghost::limited_item
