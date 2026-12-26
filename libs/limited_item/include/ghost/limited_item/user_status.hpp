#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string_view>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::limited_item {

// 1 人のユーザーの、限定アイテムの状態の読み書き。
// 状態を作る管理用の API が使う。
// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。

enum class ReservationStatus : std::uint8_t { kNone, kReserved, kPurchased };

// 限定アイテム 1 つと、ユーザーの状態。
struct UserStatus {
  std::int64_t limited_item_id;
  ReservationStatus status;
};

// none、reserved、purchased のどれかを読む。ほかの文字列なら nullopt を返す。
[[nodiscard]] std::optional<ReservationStatus> parse_reservation_status(
  std::string_view text
);

// 応答の本文にする。
[[nodiscard]] nlohmann::json to_json(const UserStatus& item);

// items の在庫の行を、番号の小さい順にロックし、
// トランザクションが終わるまで持つ。
// ない限定アイテムがあれば、そこで止め、その番号を返す。
// すべてあれば nullopt を返す。
//
// 購入と同じ順にして、デッドロックを防ぐため、
// ユーザーの行をロックする前に呼ぶ。
[[nodiscard]] std::optional<std::int64_t> lock_stocks(
  db::Transaction& transaction,
  std::vector<UserStatus> items
);

// user_id のユーザーの状態を items に変え、予約数と販売数を合わせる。
// items にない限定アイテムは変えない。ジェムと所持品も変えない。
// 販売期間は確かめない。
// 新しい予約と購入の日時は now にする。
// すでにある予約の日時と、状態が同じものは変えない。
//
// 予約数が在庫を超えるなら、何も変えずに、409 の out_of_stock を返す。
//
// 先に lock_stocks で、items のすべての在庫の行をロックしてから呼ぶ。
// items には、同じ限定アイテムを 2 回入れない。
[[nodiscard]] std::optional<http::Error> change_user_statuses(
  db::Transaction& transaction,
  std::int64_t user_id,
  const std::vector<UserStatus>& items,
  sim::Clock::TimePoint now
);

// user_id のユーザーが予約したか購入した限定アイテムを、番号の小さい順に返す。
[[nodiscard]] std::vector<UserStatus> read_user_statuses(
  db::Transaction& transaction,
  std::int64_t user_id
);

}  // namespace ghost::limited_item
