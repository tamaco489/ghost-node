#include "ghost/limited_item/status.hpp"

#include <nlohmann/json.hpp>
#include <utility>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_response.hpp"
#include "not_found.hpp"
#include "time_point.hpp"

namespace ghost::limited_item {

std::variant<Status, http::Error> read_status(db::Transaction& transaction,
                                              std::int64_t id,
                                              std::int64_t user_id) {
  // 文を分けると、間に確定した予約が、在庫と自分の状態の片方だけに入る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result result = transaction.execute(
      "SELECT item.item_id, stock.price_paid_gems, stock.stock_total, "
      "stock.reserved_count, stock.sold_count, stock.sale_starts_at, "
      "stock.sale_ends_at, "
      "CASE WHEN reservation.id IS NULL THEN 'none' "
      "WHEN reservation.purchased_at IS NULL THEN 'reserved' "
      "ELSE 'purchased' END "
      "FROM limited_item_stocks AS stock "
      "JOIN limited_items AS item ON item.id = stock.limited_item_id "
      "LEFT JOIN limited_item_reservations AS reservation "
      "ON reservation.limited_item_id = stock.limited_item_id "
      "AND reservation.user_id = $2 "
      "WHERE stock.limited_item_id = $1",
      {id, user_id});
  if (result.rows.empty()) {
    return not_found(id);
  }
  const db::Row& row = result.rows.at(0);
  return Status{.item = {.id = id,
                         .item_id = row.at(0).get<std::int64_t>(),
                         .price_paid_gems = row.at(1).get<std::int64_t>(),
                         .stock_total = row.at(2).get<std::int32_t>(),
                         .reserved_count = row.at(3).get<std::int32_t>(),
                         .sold_count = row.at(4).get<std::int32_t>(),
                         .sale_starts_at = to_time_point(row.at(5)),
                         .sale_ends_at = to_time_point(row.at(6))},
                .my_status = row.at(7).get<std::string>()};
}

server::Handler status_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/)
            -> std::variant<std::int64_t, http::Error> {
          const auto id =
              http::parse_id(exchange->parameters.at("limited_item_id"));
          if (!id) {
            return http::invalid_id("limited_item_id");
          }
          return *id;
        },
        [](db::Transaction& transaction, const auth::Authenticated& caller,
           std::int64_t id) {
          return read_status(transaction, id, caller.user_id);
        },
        [exchange](Status status) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [status = std::move(status)] {
                                return http::json_response(
                                    200,
                                    to_json(status.item, status.my_status));
                              }};
        });
  };
}

}  // namespace ghost::limited_item
