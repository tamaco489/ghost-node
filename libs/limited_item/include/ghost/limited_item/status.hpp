#pragma once

#include <cstdint>
#include <string>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/limited_item/stock.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::limited_item {

// 限定アイテムの現在の値と、1 人のユーザーの状態。
struct Status {
  LimitedItem item;
  // none、reserved、purchased のどれか
  std::string my_status;
};

// 限定アイテム 1 つの現在の値と、user_id のユーザーの状態を読む。
// 行をロックしないので、予約がロックを持っていても待たず、確定済みの値を返す。
// 限定アイテムがなければ、404 の limited_item_not_found を返す。
[[nodiscard]] std::variant<Status, http::Error> read_status(
  db::Transaction& transaction,
  std::int64_t id,
  std::int64_t user_id
);

// 限定アイテムの現在の値と、トークンのユーザーの状態を返す処理を作る。
// 販売期間の外でも返す。注入した遅延を待つのは、200 を返すときだけ。
// 待つ間は、ワーカーと DB の接続を使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler status_handler(const sim::Clock& clock);
server::Handler status_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::limited_item
