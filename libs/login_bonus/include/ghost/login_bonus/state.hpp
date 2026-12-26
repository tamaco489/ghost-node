#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

#include "ghost/db/connection.hpp"

namespace ghost::login_bonus {

// 外から設定できる連続日数の上限。
// next_consecutive_days が 1 を足しても、std::int32_t があふれない値にする。
inline constexpr std::int32_t kMaxConsecutiveDays = 1'000'000'000;

// ログインボーナスの受け取りの状態。
// 日付は、どれも日本時間の暦の日付。
// sim::japan_date の値を std::chrono::sys_days に変えたもの。
struct State {
  // 最後に受け取った日。なければ、受け取ったことがない
  std::optional<std::chrono::sys_days> last_date;
  // last_date があれば 1 以上。報酬が一巡しても 1 に戻さない
  std::int32_t consecutive_days;
};

// today に受け取ると、連続日数が何日になるかを返す。受け取り済みなら nullopt。
//
// 最後に受け取った日が today より後でも、受け取り済みとする。
// 時刻を前の日に戻したときに、もう一度受け取れないようにするため。
[[nodiscard]] std::optional<std::int32_t> next_consecutive_days(
    const State& state, std::chrono::sys_days today);

// 下の関数は、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。
// ログインボーナスの行がなければ、データが壊れている。
// その場合は std::runtime_error を投げる。

// 行をロックしない。
// 読んだ値をもとに変えるときは、先にユーザーの行をロックする。
// ロックは auth::lock_user で取る。
[[nodiscard]] State read_state(db::Transaction& transaction,
                               std::int64_t user_id);

// 状態を置き換える。先に auth::lock_user でユーザーの行をロックしてから呼ぶ。
void write_state(db::Transaction& transaction, std::int64_t user_id,
                 const State& state);

}  // namespace ghost::login_bonus
