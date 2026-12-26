#pragma once

#include <cstdint>
#include <functional>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/master/items.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::limited_item {

// 確定する前の購入。
struct Purchase {
  std::int64_t limited_item_id;
  // 付与したアイテムの、付与したあとの枠
  inventory::Slot item;
  // 支払ったあとの残高
  wallet::Balance wallet;
};

// user_id のユーザーが予約した限定アイテムを、有償のジェムで買う。
// ジェムの消費、アイテムの付与、購入の記録、販売数、履歴を、
// 渡されたトランザクションの中で書くだけで、確定しない。
//
// 在庫の行、ユーザーの行の順にロックし、トランザクションが終わるまで持つ。
// 在庫の行のロックを取った直後に wait_in_lock を 1 回だけ呼ぶ。
// 戻ってから、clock を 1 回だけ読む。
// ユーザーの行は、購入の状態を確かめたあとにロックする。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - 限定アイテムがない: 404 の limited_item_not_found。wait_in_lock を呼ばない
// - 販売期間 (開始 <= 今 < 終了) の外: 409 の not_on_sale
// - 予約していない: 409 の not_reserved
// - 購入済み: 409 の already_purchased
// - 有償のジェムが価格より少ない: 422 の insufficient_gems
//
// ユーザーがいないときと、売るアイテムがマスターにないときは、
// std::runtime_error を投げる。
[[nodiscard]] std::variant<Purchase, http::Error> purchase(
    db::Transaction& transaction, const master::Items& items, std::int64_t id,
    std::int64_t user_id, const sim::Clock& clock,
    const std::function<void()>& wait_in_lock);

// トークンのユーザーが、パスの limited_item_id を買う処理を作る。
// 注入した遅延は、在庫の行をロックしたまま、競合用のワーカーで待つ。
// 購入を試みた 200、409、422 で待ち、400、401、404 では待たない。
//
// Idempotency-Key があれば、再送で二重に買わないようにする。
// 前回の応答と、キーの 400、409、422 は、
// 在庫の行のロックも遅延も待たずに返す。
//
// items と clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler purchase_handler(const master::Items& items,
                                               const sim::Clock& clock);
server::Handler purchase_handler(const master::Items&& items,
                                 const sim::Clock& clock) = delete;
server::Handler purchase_handler(const master::Items& items,
                                 const sim::Clock&& clock) = delete;

}  // namespace ghost::limited_item
