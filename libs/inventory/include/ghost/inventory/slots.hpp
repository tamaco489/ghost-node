#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::inventory {

// 所持品の枠の読み書き。どの関数も、渡されたトランザクションの中で SQL を
// 流すだけで、確定しない。DB の失敗では ghost::db::Error を、そのまま投げる。
//
// 枠の行はロックしない。先に auth::lock_user
// で、持ち主の行をロックしてから呼ぶ。
// 枠がないときと、ほかのユーザーの枠のときは、区別せずに、ないものとして扱う。

// 所持品の枠。
struct Slot {
  std::int64_t item_uid;
  std::int64_t item_id;
  std::int32_t quantity;
  // 枠を作った日時。ミリ秒に切り捨てる
  sim::Clock::TimePoint acquired_at;
};

// 応答の本文にする。
[[nodiscard]] nlohmann::json to_json(const Slot& slot);

// item_uid、item_id、quantity、acquired_at の順に並んだ列から作る。
[[nodiscard]] Slot to_slot(const db::Row& row);

// user_id のユーザーのすべての枠を、item_id、item_uid の昇順に読む。
[[nodiscard]] std::vector<Slot> read_slots(db::Transaction& transaction,
                                           std::int64_t user_id);

// user_id のユーザーの枠を読む。
[[nodiscard]] std::optional<Slot> find_slot(db::Transaction& transaction,
                                            std::int64_t user_id,
                                            std::int64_t item_uid);

// find_slot で読んだ枠から quantity 個を減らし、残りの数を返す。0 になった枠は
// 消す。quantity が 1 より小さいか、枠の数より大きければ
// std::invalid_argument、 枠の行がなければ std::runtime_error を投げる。
std::int32_t take_from_slot(db::Transaction& transaction, const Slot& slot,
                            std::int32_t quantity);

// user_id のユーザーの枠を、数量ごと消す。消したら true、枠がなければ false を
// 返す。
[[nodiscard]] bool delete_slot(db::Transaction& transaction,
                               std::int64_t user_id, std::int64_t item_uid);

// これから作る枠。
struct NewSlot {
  std::int64_t item_id;
  // 1 からアイテムの max_stack まで
  std::int32_t quantity;
};

// user_id のユーザーの枠をすべて消し、slots の順に作り直す。acquired_at は now
// にする。アイテムがあるか、数が正しいかは、呼ぶ側が先に確かめる。
void replace_slots(db::Transaction& transaction, std::int64_t user_id,
                   const std::vector<NewSlot>& slots,
                   sim::Clock::TimePoint now);

// 枠がないときの、404 の item_not_found。ほかのユーザーの枠かは、分からない
// ようにする。
[[nodiscard]] http::Error slot_not_found(std::int64_t item_uid);

}  // namespace ghost::inventory
