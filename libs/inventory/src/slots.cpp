#include "ghost/inventory/slots.hpp"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

#include "ghost/db/id_array.hpp"

namespace ghost::inventory {
namespace {

std::vector<Slot> to_slots(const db::Result& result) {
  std::vector<Slot> slots;
  slots.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    slots.push_back(to_slot(row));
  }
  return slots;
}

// 1 個ずつ別の枠を作る。
Granted grant_separately(db::Transaction& transaction, std::int64_t user_id,
                         std::int64_t item_id, std::int64_t quantity,
                         sim::Clock::TimePoint now) {
  const db::Result inserted = transaction.execute(
      "INSERT INTO inventories (user_id, item_id, quantity, acquired_at) "
      "SELECT $1, $2, 1, $4 FROM generate_series(1, $3::bigint) "
      "RETURNING item_uid, item_id, quantity, acquired_at",
      {user_id, item_id, quantity, now});
  Granted granted{.added = quantity, .slots = {}};
  granted.slots.reserve(inserted.rows.size());
  for (const db::Row& row : inserted.rows) {
    granted.slots.push_back(to_slot(row));
  }
  // RETURNING の順は決まっていない
  std::ranges::sort(granted.slots, {}, &Slot::item_uid);
  return granted;
}

// 1 つの枠にまとめる。
// 呼ぶのは grant_item だけで、item_id と max_stack を取り違えると、付与の
// テストが失敗する
Granted grant_stacked(db::Transaction& transaction, std::int64_t user_id,
                      // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                      std::int64_t item_id, std::int32_t max_stack,
                      std::int64_t quantity, sim::Clock::TimePoint now) {
  const db::Result found = transaction.execute(
      "SELECT item_uid, item_id, quantity, acquired_at FROM inventories "
      "WHERE user_id = $1 AND item_id = $2 "
      "ORDER BY acquired_at, item_uid LIMIT 1",
      {user_id, item_id});
  if (found.rows.empty()) {
    const auto added = std::min<std::int64_t>(quantity, max_stack);
    const db::Result inserted = transaction.execute(
        "INSERT INTO inventories (user_id, item_id, quantity, acquired_at) "
        "VALUES ($1, $2, $3, $4) "
        "RETURNING item_uid, item_id, quantity, acquired_at",
        {user_id, item_id, static_cast<std::int32_t>(added), now});
    return {.added = added, .slots = {to_slot(inserted.rows.at(0))}};
  }
  Slot slot = to_slot(found.rows.at(0));
  const auto space = std::max<std::int64_t>(max_stack - slot.quantity, 0);
  const auto added = std::min(quantity, space);
  if (added > 0) {
    slot.quantity += static_cast<std::int32_t>(added);
    const db::Result updated = transaction.execute(
        "UPDATE inventories SET quantity = $2 WHERE item_uid = $1",
        {slot.item_uid, slot.quantity});
    if (updated.affected_rows != 1) {
      throw std::runtime_error("ロックの中で読んだ所持品の枠がない");
    }
  }
  return {.added = added, .slots = {slot}};
}

}  // namespace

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
  return to_slots(result);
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

std::vector<Slot> read_oldest_slots(db::Transaction& transaction,
                                    std::int64_t user_id,
                                    std::int64_t item_id) {
  const db::Result result = transaction.execute(
      "SELECT item_uid, item_id, quantity, acquired_at FROM inventories "
      "WHERE user_id = $1 AND item_id = $2 ORDER BY acquired_at, item_uid",
      {user_id, item_id});
  return to_slots(result);
}

void take_from_slots(db::Transaction& transaction,
                     const std::vector<Slot>& slots, std::int64_t quantity) {
  if (quantity < 1 || quantity > total_quantity(slots)) {
    throw std::invalid_argument(
        "枠から減らす数が、1 から枠の数の合計までにない");
  }
  std::int64_t rest = quantity;
  for (const Slot& slot : slots) {
    if (rest == 0) {
      break;
    }
    const auto taken =
        static_cast<std::int32_t>(std::min<std::int64_t>(rest, slot.quantity));
    take_from_slot(transaction, slot, taken);
    rest -= taken;
  }
}

std::int64_t total_quantity(const std::vector<Slot>& slots) {
  std::int64_t total = 0;
  for (const Slot& slot : slots) {
    total += slot.quantity;
  }
  return total;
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
      {user_id, db::to_array_text(item_ids), db::to_array_text(quantities),
       now});
}

Granted grant_item(db::Transaction& transaction, std::int64_t user_id,
                   std::int64_t item_id, const master::Item& item,
                   std::int64_t quantity, sim::Clock::TimePoint now) {
  if (quantity < 1) {
    throw std::invalid_argument("付与する数が 1 より小さい");
  }
  if (item.max_stack == 1) {
    return grant_separately(transaction, user_id, item_id, quantity, now);
  }
  return grant_stacked(transaction, user_id, item_id, item.max_stack, quantity,
                       now);
}

http::Error slot_not_found(std::int64_t item_uid) {
  return {.status = 404,
          .code = "item_not_found",
          .message = "item " + std::to_string(item_uid) + " was not found"};
}

}  // namespace ghost::inventory
