#pragma once

#include "ghost/master/items.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::admin {

// PUT /admin/users/{user_id} の処理を作る。
// 次の状態を変え、変えたあとの状態を返す。
// ユーザーのトークンの期限、通貨、スタミナ、所持品、プレゼント、
// ログインボーナスの状態、進行中のクエスト、限定アイテムの予約と購入の状態。
// 返すスタミナは、回復を計算しない DB の値。
// 所持品は、書いたものだけに置き換える。枠を作った日時は、clock の今になる。
//
// items、quests、clock は参照を持ち続けるので、
// 処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler user_handler(const master::Items& items,
                                           const master::Quests& quests,
                                           const sim::Clock& clock);
server::Handler user_handler(const master::Items&& items,
                             const master::Quests& quests,
                             const sim::Clock& clock) = delete;
server::Handler user_handler(const master::Items& items,
                             const master::Quests&& quests,
                             const sim::Clock& clock) = delete;
server::Handler user_handler(const master::Items& items,
                             const master::Quests& quests,
                             const sim::Clock&& clock) = delete;

}  // namespace ghost::admin
