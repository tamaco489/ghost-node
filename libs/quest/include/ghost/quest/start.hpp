#pragma once

#include <cstdint>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/quest/progress.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/user/stamina.hpp"

namespace ghost::quest {

// クエストを始めたあとの状態。
struct Started {
  Progress progress;
  user::Stamina stamina;
};

// user_id のユーザーのスタミナを quest の stamina_cost だけ減らし、quest を
// 進行中にする。渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。clock は、
// ロックを取ったあとに 1 回だけ読む。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - 進行中のクエストがある: 409 の quest_in_progress
// - 時間で回復した分を含めても、スタミナが足りない: 422 の
//   insufficient_stamina
//
// ユーザーがいなければ std::runtime_error を投げる。
[[nodiscard]] std::variant<Started, http::Error> start_quest(
    db::Transaction& transaction, std::int64_t user_id,
    const master::Quest& quest, const sim::Clock& clock);

// パスの quest_id のクエストを始める処理を作る。
// 注入した遅延は、200、409、422 で、確定したあとに待つ。400、401、404 では
// 待たない。
//
// quests と clock は参照を持ち続けるので、処理を登録した Server より長く
// 生かす。
[[nodiscard]] server::Handler start_handler(const master::Quests& quests,
                                            const sim::Clock& clock);
server::Handler start_handler(const master::Quests&& quests,
                              const sim::Clock& clock) = delete;
server::Handler start_handler(const master::Quests& quests,
                              const sim::Clock&& clock) = delete;

}  // namespace ghost::quest
