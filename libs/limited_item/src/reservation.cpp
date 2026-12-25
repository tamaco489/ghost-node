#include "ghost/limited_item/reservation.hpp"

#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <utility>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_response.hpp"
#include "not_found.hpp"

namespace ghost::limited_item {
namespace {

http::Error conflict(std::string code, std::int64_t id,
                     const std::string& reason) {
  return {.status = 409,
          .code = std::move(code),
          .message = "limited item " + std::to_string(id) + " is " + reason};
}

http::Error already_reserved(std::int64_t id) {
  return conflict("already_reserved", id, "already reserved by the user");
}

http::Response to_response(const Reservation& reservation) {
  return http::json_response(
      201, {{"reservation_id", reservation.id},
            {"limited_item_id", reservation.limited_item_id},
            {"reserved_at", sim::to_utc_text(reservation.reserved_at)}});
}

}  // namespace

std::variant<Reservation, http::Error> reserve(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    const sim::Clock& clock, const std::function<void()>& wait_in_lock) {
  // ロックを取る文では、その行だけを読む。予約の表を一緒に読むと、待ったあとに、
  // その表だけ古い値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result stocks = transaction.execute(
      "SELECT stock_total, reserved_count, sale_starts_at, sale_ends_at "
      "FROM limited_item_stocks WHERE limited_item_id = $1 FOR UPDATE",
      {id});
  if (stocks.rows.empty()) {
    return not_found(id);
  }
  wait_in_lock();
  const auto now = clock.now();

  const db::Row& stock = stocks.rows.at(0);
  if (now < stock.at(2).get<db::Timestamp>() ||
      now >= stock.at(3).get<db::Timestamp>()) {
    return conflict("not_on_sale", id, "not on sale");
  }
  const db::Result reserved = transaction.execute(
      "SELECT id FROM limited_item_reservations "
      "WHERE limited_item_id = $1 AND user_id = $2",
      {id, user_id});
  if (!reserved.rows.empty()) {
    return already_reserved(id);
  }
  if (stock.at(1).get<std::int32_t>() >= stock.at(0).get<std::int32_t>()) {
    return conflict("out_of_stock", id, "out of stock");
  }

  // 在庫の行をロックせずに足された予約があっても、一意の制約の違反にしない
  const db::Result inserted = transaction.execute(
      "INSERT INTO limited_item_reservations "
      "(limited_item_id, user_id, reserved_at) VALUES ($1, $2, $3) "
      "ON CONFLICT (limited_item_id, user_id) DO NOTHING RETURNING id",
      {id, user_id, now});
  if (inserted.rows.empty()) {
    return already_reserved(id);
  }
  transaction.execute(
      "UPDATE limited_item_stocks SET reserved_count = reserved_count + 1 "
      "WHERE limited_item_id = $1",
      {id});
  return Reservation{.id = inserted.rows.at(0).at(0).get<std::int64_t>(),
                     .limited_item_id = id,
                     .reserved_at = now};
}

server::Handler reservation_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kContention, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/)
            -> std::variant<std::int64_t, http::Error> {
          const auto id =
              http::parse_id(exchange->parameters.at("limited_item_id"));
          if (!id) {
            return http::invalid_id("limited_item_id");
          }
          return *id;
        },
        [exchange, &clock](db::Transaction& transaction,
                           const auth::Authenticated& caller, std::int64_t id) {
          return reserve(transaction, id, caller.user_id, clock, [&exchange] {
            // 1 つの行の取り合いを再現するため、トランザクションを開いたまま、
            // ワーカーのスレッドで待つ
            std::this_thread::sleep_for(exchange->take_delay());
          });
        },
        to_response);
  };
}

}  // namespace ghost::limited_item
