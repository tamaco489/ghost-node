#include "ghost/limited_item/user_item.hpp"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "conflict.hpp"

namespace ghost::limited_item {
namespace {

// 状態の変更と、それで増える数。
struct Change {
  UserItem item;
  std::int32_t reserved;
  std::int32_t sold;
};

std::string_view to_text(UserItemStatus status) {
  switch (status) {
    case UserItemStatus::kNone:
      return "none";
    case UserItemStatus::kReserved:
      return "reserved";
    case UserItemStatus::kPurchased:
      return "purchased";
  }
  throw std::logic_error("知らない UserItemStatus");
}

// 購入済みは、予約数と販売数の両方に数える
std::int32_t reserved_count(UserItemStatus status) {
  return status == UserItemStatus::kNone ? 0 : 1;
}
std::int32_t sold_count(UserItemStatus status) {
  return status == UserItemStatus::kPurchased ? 1 : 0;
}

// 予約の行を、なしなら消し、ほかなら書く。
void write_record(db::Transaction& transaction, std::int64_t user_id,
                  const UserItem& item, sim::Clock::TimePoint now) {
  const std::int64_t id = item.limited_item_id;
  if (item.status == UserItemStatus::kNone) {
    transaction.execute(
        "DELETE FROM limited_item_reservations "
        "WHERE limited_item_id = $1 AND user_id = $2",
        {id, user_id});
    return;
  }
  std::optional<db::Timestamp> purchased_at;
  if (item.status == UserItemStatus::kPurchased) {
    purchased_at = now;
  }
  transaction.execute(
      "INSERT INTO limited_item_reservations "
      "(limited_item_id, user_id, reserved_at, purchased_at) "
      "VALUES ($1, $2, $3, $4) ON CONFLICT (limited_item_id, user_id) "
      "DO UPDATE SET purchased_at = EXCLUDED.purchased_at",
      {id, user_id, now, purchased_at});
}

void write_change(db::Transaction& transaction, std::int64_t user_id,
                  const Change& change, sim::Clock::TimePoint now) {
  const std::int64_t id = change.item.limited_item_id;
  write_record(transaction, user_id, change.item, now);
  transaction.execute(
      "UPDATE limited_item_stocks SET reserved_count = reserved_count + $2, "
      "sold_count = sold_count + $3 WHERE limited_item_id = $1",
      {id, change.reserved, change.sold});
}

}  // namespace

std::optional<UserItemStatus> parse_user_item_status(std::string_view text) {
  for (const auto status : {UserItemStatus::kNone, UserItemStatus::kReserved,
                            UserItemStatus::kPurchased}) {
    if (text == to_text(status)) {
      return status;
    }
  }
  return std::nullopt;
}

nlohmann::json to_json(const UserItem& item) {
  return {{"limited_item_id", item.limited_item_id},
          {"status", to_text(item.status)}};
}

std::optional<std::int64_t> lock_stocks(db::Transaction& transaction,
                                        std::vector<UserItem> items) {
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  std::ranges::sort(items, {}, &UserItem::limited_item_id);
  for (const UserItem& item : items) {
    const db::Result stocks = transaction.execute(
        "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = $1 "
        "FOR UPDATE",
        {item.limited_item_id});
    if (stocks.rows.empty()) {
      return item.limited_item_id;
    }
  }
  return std::nullopt;
}

std::optional<http::Error> change_user_items(db::Transaction& transaction,
                                             std::int64_t user_id,
                                             const std::vector<UserItem>& items,
                                             sim::Clock::TimePoint now) {
  std::vector<Change> changes;
  changes.reserve(items.size());
  for (const UserItem& item : items) {
    // 在庫の行をロックしたあとの別の文なので、待っている間に確定した予約も読める
    // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
    const db::Result result = transaction.execute(
        "SELECT stock.stock_total, stock.reserved_count, reservation.id, "
        "reservation.purchased_at FROM limited_item_stocks AS stock "
        "LEFT JOIN limited_item_reservations AS reservation "
        "ON reservation.limited_item_id = stock.limited_item_id "
        "AND reservation.user_id = $2 WHERE stock.limited_item_id = $1",
        {item.limited_item_id, user_id});
    if (result.rows.empty()) {
      throw std::runtime_error("ロックしたはずの限定アイテムの在庫がない");
    }
    const db::Row& row = result.rows.at(0);
    auto current = UserItemStatus::kNone;
    if (!row.at(2).is_null()) {
      current = row.at(3).is_null() ? UserItemStatus::kReserved
                                    : UserItemStatus::kPurchased;
    }
    if (current == item.status) {
      continue;
    }
    const Change change{
        .item = item,
        .reserved = reserved_count(item.status) - reserved_count(current),
        .sold = sold_count(item.status) - sold_count(current)};
    if (row.at(1).get<std::int32_t>() + change.reserved >
        row.at(0).get<std::int32_t>()) {
      return conflict("out_of_stock", item.limited_item_id, "out of stock");
    }
    changes.push_back(change);
  }
  for (const Change& change : changes) {
    write_change(transaction, user_id, change, now);
  }
  return std::nullopt;
}

std::vector<UserItem> read_user_items(db::Transaction& transaction,
                                      std::int64_t user_id) {
  const db::Result result = transaction.execute(
      "SELECT limited_item_id, purchased_at FROM limited_item_reservations "
      "WHERE user_id = $1 ORDER BY limited_item_id",
      {user_id});
  std::vector<UserItem> items;
  items.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    items.push_back({.limited_item_id = row.at(0).get<std::int64_t>(),
                     .status = row.at(1).is_null()
                                   ? UserItemStatus::kReserved
                                   : UserItemStatus::kPurchased});
  }
  return items;
}

}  // namespace ghost::limited_item
