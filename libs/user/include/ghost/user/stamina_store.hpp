#pragma once

#include <cstdint>

#include "ghost/db/connection.hpp"
#include "ghost/user/stamina.hpp"

namespace ghost::user {

// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。
// スタミナの行がなければ、データが壊れているので、std::runtime_error を投げる。

// DB の値を、回復を計算せずに読む。行をロックしない。
// 読んだ値をもとに変えるときは、
// 先に auth::lock_user でユーザーの行をロックする。
[[nodiscard]] StoredStamina read_stamina(db::Transaction& transaction,
                                         std::int64_t user_id);

// DB の値を置き換える。current は 0 以上にする。
// 先に auth::lock_user でユーザーの行をロックしてから呼ぶ。
void write_stamina(db::Transaction& transaction, std::int64_t user_id,
                   const StoredStamina& stamina);

}  // namespace ghost::user
