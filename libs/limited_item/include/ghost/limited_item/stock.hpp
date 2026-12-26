#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string_view>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::limited_item {

// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。
//
// 在庫の行をロックし、トランザクションが終わるまで持つ。
// ほかのトランザクションがロックしていれば待つ。
// 予約の記録は、ロックを取ったあとの別の文で消すので、
// 待っている間に確定した予約も消える。

// 限定アイテムの現在の値。
struct LimitedItem {
  std::int64_t id;
  // 売るアイテムの番号
  std::int64_t item_id;
  std::int64_t price_paid_gems;
  std::int32_t stock_total;
  // 購入済みの数も含む
  std::int32_t reserved_count;
  std::int32_t sold_count;
  sim::Clock::TimePoint sale_starts_at;
  sim::Clock::TimePoint sale_ends_at;
};

// 応答の本文にする。
// my_status は、呼び出したユーザーの状態 (none、reserved、purchased)。
[[nodiscard]] nlohmann::json to_json(const LimitedItem& item,
                                     std::string_view my_status);

// 現在の値の変更。値のない項目は変えない。数は 0 以上にする。
struct StockChange {
  std::optional<std::int32_t> stock_total = std::nullopt;
  std::optional<std::int64_t> price_paid_gems = std::nullopt;
  std::optional<sim::Clock::TimePoint> sale_starts_at = std::nullopt;
  std::optional<sim::Clock::TimePoint> sale_ends_at = std::nullopt;
  // true なら、予約と購入の記録を消し、予約数と販売数を 0 にする
  bool clear_records = false;
};

// 限定アイテム 1 つの現在の値を変え、変えたあとの値を返す。
// 初期値 (limited_items の表) は変えない。
//
// 次のときは、何も変えずに Error を返す。
// - 限定アイテムがない: 404 の limited_item_not_found
// - 変えたあとの販売の開始が、終了と同じか後: 400 の invalid_parameter
// - 変えたあとの在庫が予約数より小さい: 409 の stock_below_reserved。
//   clear_records が true なら起きない
[[nodiscard]] std::variant<LimitedItem, http::Error> change_stock(
    db::Transaction& transaction, std::int64_t id, const StockChange& change);

// すべての限定アイテムを初期値に戻し、予約と購入の記録をすべて消す。
// 初期値のない限定アイテムがあれば std::runtime_error を投げる。
void restore_stocks(db::Transaction& transaction);

}  // namespace ghost::limited_item
