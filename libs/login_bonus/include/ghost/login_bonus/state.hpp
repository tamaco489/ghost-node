#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

#include "ghost/db/connection.hpp"

namespace ghost::login_bonus {

// ログインボーナスの受け取りの状態。日付は、どれも日本時間の暦の日付で、
// sim::japan_date の値を std::chrono::sys_days に変えたもの。
struct State {
  // 最後に受け取った日。なければ、受け取ったことがない
  std::optional<std::chrono::sys_days> last_date;
  // last_date があれば 1 以上。報酬が一巡しても 1 に戻さない
  std::int32_t consecutive_days;
};

// today に受け取ると、連続日数が何日になるかを返す。受け取り済みなら nullopt。
//
// 最後に受け取った日が today より後でも、受け取り済みとする。時刻を前の日に
// 戻したときに、もう一度受け取れないようにするため。
[[nodiscard]] std::optional<std::int32_t> next_consecutive_days(
    const State& state, std::chrono::sys_days today);

// 下の関数は、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。ログインボーナスの行が
// なければ、データが壊れているので、std::runtime_error を投げる。

// 行をロックしない。読んだ値をもとに変えるときは、先に auth::lock_user で
// ユーザーの行をロックする。
[[nodiscard]] State read_state(db::Transaction& transaction,
                               std::int64_t user_id);

// 状態を置き換える。先に auth::lock_user でユーザーの行をロックしてから呼ぶ。
void write_state(db::Transaction& transaction, std::int64_t user_id,
                 const State& state);

}  // namespace ghost::login_bonus
