#include "ghost/limited_item/stock.hpp"

#include <chrono>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace ghost::limited_item {
namespace {

sim::Clock::TimePoint to_time_point(const db::Value& value) {
  return std::chrono::floor<std::chrono::milliseconds>(
      value.get<db::Timestamp>());
}

// 在庫の行をロックして読む。限定アイテムがなければ nullopt を返す。
std::optional<LimitedItem> lock_stock(db::Transaction& transaction,
                                      std::int64_t id) {
  // ロックを取る文では、その行だけを読む。ほかの表を一緒に読むと、待ったあとに、
  // その表だけ古い値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result stocks = transaction.execute(
      "SELECT price_paid_gems, stock_total, reserved_count, sold_count, "
      "sale_starts_at, sale_ends_at "
      "FROM limited_item_stocks WHERE limited_item_id = $1 FOR UPDATE",
      {id});
  if (stocks.rows.empty()) {
    return std::nullopt;
  }
  const db::Result items = transaction.execute(
      "SELECT item_id FROM limited_items WHERE id = $1", {id});
  if (items.rows.empty()) {
    throw std::runtime_error("在庫のある限定アイテムが limited_items にない");
  }
  const db::Row& stock = stocks.rows.at(0);
  return LimitedItem{.id = id,
                     .item_id = items.rows.at(0).at(0).get<std::int64_t>(),
                     .price_paid_gems = stock.at(0).get<std::int64_t>(),
                     .stock_total = stock.at(1).get<std::int32_t>(),
                     .reserved_count = stock.at(2).get<std::int32_t>(),
                     .sold_count = stock.at(3).get<std::int32_t>(),
                     .sale_starts_at = to_time_point(stock.at(4)),
                     .sale_ends_at = to_time_point(stock.at(5))};
}

}  // namespace

nlohmann::json to_json(const LimitedItem& item, std::string_view my_status) {
  return {{"id", item.id},
          {"item_id", item.item_id},
          {"price_paid_gems", item.price_paid_gems},
          {"stock_total", item.stock_total},
          {"reserved_count", item.reserved_count},
          {"sold_count", item.sold_count},
          {"remaining", item.stock_total - item.reserved_count},
          {"sale_starts_at", sim::to_utc_text(item.sale_starts_at)},
          {"sale_ends_at", sim::to_utc_text(item.sale_ends_at)},
          {"my_status", my_status}};
}

std::variant<LimitedItem, http::Error> change_stock(
    db::Transaction& transaction, std::int64_t id, const StockChange& change) {
  const auto current = lock_stock(transaction, id);
  if (!current) {
    return http::Error{
        .status = 404,
        .code = "limited_item_not_found",
        .message = "limited item " + std::to_string(id) + " was not found"};
  }

  LimitedItem item = *current;
  item.stock_total = change.stock_total.value_or(item.stock_total);
  item.price_paid_gems = change.price_paid_gems.value_or(item.price_paid_gems);
  item.sale_starts_at = change.sale_starts_at.value_or(item.sale_starts_at);
  item.sale_ends_at = change.sale_ends_at.value_or(item.sale_ends_at);
  if (change.clear_records) {
    item.reserved_count = 0;
    item.sold_count = 0;
  }
  if (item.sale_starts_at >= item.sale_ends_at) {
    return http::invalid_parameter(
        "sale_starts_at must be before sale_ends_at, including the current "
        "value of an omitted field");
  }
  if (item.stock_total < item.reserved_count) {
    return http::Error{.status = 409,
                       .code = "stock_below_reserved",
                       .message =
                           "stock_total must be at least the reserved "
                           "count, " +
                           std::to_string(item.reserved_count)};
  }

  if (change.clear_records) {
    transaction.execute(
        "DELETE FROM limited_item_reservations WHERE limited_item_id = $1",
        {id});
  }
  // item の日時はミリ秒に切り捨てているので、省いた日時を書き戻さない
  const std::optional<db::Timestamp> starts_at = change.sale_starts_at;
  const std::optional<db::Timestamp> ends_at = change.sale_ends_at;
  transaction.execute(
      "UPDATE limited_item_stocks SET price_paid_gems = $2, stock_total = $3, "
      "reserved_count = $4, sold_count = $5, "
      "sale_starts_at = COALESCE($6, sale_starts_at), "
      "sale_ends_at = COALESCE($7, sale_ends_at) WHERE limited_item_id = $1",
      {id, item.price_paid_gems, item.stock_total, item.reserved_count,
       item.sold_count, starts_at, ends_at});
  return item;
}

void restore_stocks(db::Transaction& transaction) {
  // UPDATE だけでは、行をロックする順番を決められない。番号の順にそろえ、
  // ほかの処理とのデッドロックを防ぐ
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  const db::Result locked = transaction.execute(
      "SELECT limited_item_id FROM limited_item_stocks "
      "ORDER BY limited_item_id FOR UPDATE",
      {});
  // すべての在庫の行をロックしたので、処理中の予約はもうない
  transaction.execute("DELETE FROM limited_item_reservations", {});
  const db::Result restored = transaction.execute(
      "UPDATE limited_item_stocks AS stock SET "
      "stock_total = item.stock_total, "
      "price_paid_gems = item.price_paid_gems, "
      "sale_starts_at = item.sale_starts_at, "
      "sale_ends_at = item.sale_ends_at, "
      "reserved_count = 0, sold_count = 0 "
      "FROM limited_items AS item WHERE item.id = stock.limited_item_id",
      {});
  if (restored.affected_rows != locked.affected_rows) {
    throw std::runtime_error("在庫のある限定アイテムが limited_items にない");
  }
}

}  // namespace ghost::limited_item
