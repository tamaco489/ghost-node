#include "ghost/inventory/slots.hpp"

#include <chrono>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

#include "id_array.hpp"

namespace ghost::inventory {

nlohmann::json to_json(const Slot& slot) {
  return {{"item_uid", slot.item_uid},
          {"item_id", slot.item_id},
          {"quantity", slot.quantity},
          {"acquired_at", sim::to_utc_text(slot.acquired_at)}};
}

Slot to_slot(const db::Row& row) {
  return {.item_uid = row.at(0).get<std::int64_t>(),
          .item_id = row.at(1).get<std::int64_t>(),
          .quantity = row.at(2).get<std::int32_t>(),
          .acquired_at = std::chrono::floor<std::chrono::milliseconds>(
              row.at(3).get<db::Timestamp>())};
}

std::vector<Slot> read_slots(db::Transaction& transaction,
                             std::int64_t user_id) {
  const db::Result result = transaction.execute(
      "SELECT item_uid, item_id, quantity, acquired_at FROM inventories "
      "WHERE user_id = $1 ORDER BY item_id, item_uid",
      {user_id});
  std::vector<Slot> slots;
  slots.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    slots.push_back(to_slot(row));
  }
  return slots;
}

std::optional<Slot> find_slot(db::Transaction& transaction,
                              std::int64_t user_id, std::int64_t item_uid) {
  const db::Result result = transaction.execute(
      "SELECT item_uid, item_id, quantity, acquired_at FROM inventories "
      "WHERE item_uid = $1 AND user_id = $2",
      {item_uid, user_id});
  if (result.rows.empty()) {
    return std::nullopt;
  }
  return to_slot(result.rows.at(0));
}

std::int32_t take_from_slot(db::Transaction& transaction, const Slot& slot,
                            std::int32_t quantity) {
  if (quantity < 1 || quantity > slot.quantity) {
    throw std::invalid_argument("枠から減らす数が、1 から枠の数までにない");
  }
  const std::int32_t remaining = slot.quantity - quantity;
  // 0 個の枠は、表の制約で残せない
  const db::Result changed =
      remaining == 0
          ? transaction.execute("DELETE FROM inventories WHERE item_uid = $1",
                                {slot.item_uid})
          : transaction.execute(
                "UPDATE inventories SET quantity = $2 WHERE item_uid = $1",
                {slot.item_uid, remaining});
  if (changed.affected_rows != 1) {
    throw std::runtime_error("ロックの中で読んだ所持品の枠がない");
  }
  return remaining;
}

bool delete_slot(db::Transaction& transaction, std::int64_t user_id,
                 std::int64_t item_uid) {
  const db::Result deleted = transaction.execute(
      "DELETE FROM inventories WHERE item_uid = $1 AND user_id = $2",
      {item_uid, user_id});
  return deleted.affected_rows == 1;
}

void replace_slots(db::Transaction& transaction, std::int64_t user_id,
                   const std::vector<NewSlot>& slots,
                   sim::Clock::TimePoint now) {
  transaction.execute("DELETE FROM inventories WHERE user_id = $1", {user_id});
  if (slots.empty()) {
    return;
  }
  std::vector<std::int64_t> item_ids;
  std::vector<std::int64_t> quantities;
  item_ids.reserve(slots.size());
  quantities.reserve(slots.size());
  for (const NewSlot& slot : slots) {
    item_ids.push_back(slot.item_id);
    quantities.push_back(slot.quantity);
  }
  transaction.execute(
      "INSERT INTO inventories (user_id, item_id, quantity, acquired_at) "
      "SELECT $1, slot.item_id, slot.quantity, $4 "
      "FROM unnest($2::bigint[], $3::int[]) "
      "WITH ORDINALITY AS slot (item_id, quantity, position) "
      "ORDER BY slot.position",
      {user_id, to_array_text(item_ids), to_array_text(quantities), now});
}

http::Error slot_not_found(std::int64_t item_uid) {
  return {.status = 404,
          .code = "item_not_found",
          .message = "item " + std::to_string(item_uid) + " was not found"};
}

}  // namespace ghost::inventory
