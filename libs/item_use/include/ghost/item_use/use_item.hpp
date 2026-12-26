#pragma once

#include <cstdint>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/master/items.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/user/stamina.hpp"

namespace ghost::item_use {

// アイテムを使ったあとの状態。
struct UsedItem {
  std::int64_t item_uid;
  // 0 なら、枠は消えている
  std::int32_t remaining_quantity;
  user::Stamina stamina;
};

// user_id のユーザーの枠から quantity 個を使い、その分のスタミナを回復する。
// スタミナは最大を超えてよい。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。
// clock は、ロックを取ったあとに 1 回だけ読む。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - 枠がないか、ほかのユーザーの枠: 404 の item_not_found
// - 消費アイテムでない: 422 の item_not_usable
// - 枠の数が足りない: 422 の insufficient_quantity
//
// quantity は 1 以上にする。
// 枠のアイテムがマスターになければ std::runtime_error を投げる。
[[nodiscard]] std::variant<UsedItem, http::Error> use_item(
    db::Transaction& transaction, const master::Items& items,
    std::int64_t user_id, std::int64_t item_uid, std::int32_t quantity,
    const sim::Clock& clock);

// パスの item_uid の枠から、本文の quantity 個を使う処理を作る。
// 注入した遅延は、200、404、422 で、確定したあとに待つ。
// 400 と 401 では待たない。
//
// items と clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler use_item_handler(const master::Items& items,
                                               const sim::Clock& clock);
server::Handler use_item_handler(const master::Items&& items,
                                 const sim::Clock& clock) = delete;
server::Handler use_item_handler(const master::Items& items,
                                 const sim::Clock&& clock) = delete;

}  // namespace ghost::item_use
