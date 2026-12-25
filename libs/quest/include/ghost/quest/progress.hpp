#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>

#include "ghost/db/connection.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::quest {

// 進行中のクエストの読み書き。1 人が同時に進められるのは 1 つだけ。
// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。
//
// 変えるときは、先に auth::lock_user でユーザーの行をロックしてから呼ぶ。

// 進行中のクエスト。
struct Progress {
  std::int64_t quest_id;
  // ミリ秒に切り捨てる
  sim::Clock::TimePoint started_at;
};

// 応答の本文にする。
[[nodiscard]] nlohmann::json to_json(const Progress& progress);

// user_id のユーザーの進行中のクエストを読む。なければ nullopt を返す。
[[nodiscard]] std::optional<Progress> read_progress(
    db::Transaction& transaction, std::int64_t user_id);

// 進行中のクエストを足す。すでにあれば、主キーの重複で ghost::db::Error を
// 投げる。
void add_progress(db::Transaction& transaction, std::int64_t user_id,
                  const Progress& progress);

// user_id のユーザーの進行中のクエストが quest_id なら、消して true を返す。
// 進行中のものがないか、別のクエストなら、何も変えずに false を返す。
[[nodiscard]] bool remove_progress(db::Transaction& transaction,
                                   std::int64_t user_id, std::int64_t quest_id);

// 進行中のクエストを progress に置き換える。nullopt なら消すだけにする。
// クエストがマスターにあるかは、呼ぶ側が先に確かめる。
void replace_progress(db::Transaction& transaction, std::int64_t user_id,
                      const std::optional<Progress>& progress);

}  // namespace ghost::quest
