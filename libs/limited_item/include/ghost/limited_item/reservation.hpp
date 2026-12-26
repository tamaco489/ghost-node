#pragma once

#include <cstdint>
#include <functional>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::limited_item {

// 確定する前の予約。
struct Reservation {
  std::int64_t id;
  std::int64_t limited_item_id;
  sim::Clock::TimePoint reserved_at;
};

// user_id のユーザーに、限定アイテムを 1 つ予約する。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 在庫の行をロックし、トランザクションが終わるまで持つ。
// ロックを取った直後に wait_in_lock を 1 回だけ呼ぶ。
// 戻ってから、clock を 1 回だけ読む。
// ロックを待つ間と wait_in_lock の間に過ぎた時間も、販売期間の判定に入れる。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - 限定アイテムがない: 404 の limited_item_not_found。wait_in_lock を呼ばない
// - 販売期間 (開始 <= 今 < 終了) の外: 409 の not_on_sale
// - 予約済みか購入済み: 409 の already_reserved
// - 在庫がすべて予約された: 409 の out_of_stock
[[nodiscard]] std::variant<Reservation, http::Error> reserve(
  db::Transaction& transaction,
  std::int64_t id,
  std::int64_t user_id,
  const sim::Clock& clock,
  const std::function<void()>& wait_in_lock
);

// トークンのユーザーに、パスの limited_item_id を 1 つ予約する処理を作る。
// 注入した遅延は、在庫の行をロックしたまま、競合用のワーカーで待つ。
// 201 と 409 で待ち、400、401、404 では待たない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler reservation_handler(const sim::Clock& clock);
server::Handler reservation_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::limited_item
