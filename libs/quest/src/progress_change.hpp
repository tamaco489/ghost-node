#pragma once

#include <cstdint>

#include "ghost/db/connection.hpp"
#include "ghost/quest/progress.hpp"

namespace ghost::quest {

// 進行中のクエストを足し引きする。quest の中だけで使う。
// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。
//
// 変えるときは、先に auth::lock_user でユーザーの行をロックしてから呼ぶ。

// 進行中のクエストを足す。すでにあれば、主キーの重複で ghost::db::Error を
// 投げる。
void add_progress(db::Transaction& transaction, std::int64_t user_id,
                  const Progress& progress);

// user_id のユーザーの進行中のクエストが quest_id なら、消して true を返す。
// 進行中のものがないか、別のクエストなら、何も変えずに false を返す。
[[nodiscard]] bool remove_progress(db::Transaction& transaction,
                                   std::int64_t user_id, std::int64_t quest_id);

}  // namespace ghost::quest
