#pragma once

#include <cstdint>
#include <optional>

#include "ghost/db/connection.hpp"
#include "ghost/master/login_bonus_rewards.hpp"
#include "ghost/present/reward.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::login_bonus {

// 受け取った結果。
struct Received {
  // 受け取ったあとの連続日数。1 以上
  std::int32_t consecutive_days;
  // プレゼントに入れた報酬。その日の分を受け取り済みなら nullopt
  std::optional<present::Reward> reward;
};

// user_id のユーザーに、今日 (日本時間) の報酬を、期限が 30 日のプレゼントで
// 渡す。受け取り済みなら、何も変えない。渡されたトランザクションの中で SQL を
// 流すだけで、確定しない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。ユーザーが
// いなければ nullopt を返す。clock は、ロックを取ったあとに 1 回だけ読む。
[[nodiscard]] std::optional<Received> receive(
    db::Transaction& transaction, const master::LoginBonusRewards& rewards,
    std::int64_t user_id, const sim::Clock& clock);

// トークンのユーザーが、その日のログインボーナスを受け取る処理を作る。
//
// まだ受け取っていないかを先に読み、受け取っていないときだけ遅延を待ってから
// 受け取る。待つ間は、ロックも、ワーカーも、DB の接続も使わない。同じユーザーが
// 同時に送ると、待ったのに受け取れないことがある。
//
// rewards と clock は参照を持ち続けるので、処理を登録した Server より長く
// 生かす。
[[nodiscard]] server::Handler receive_handler(
    const master::LoginBonusRewards& rewards, const sim::Clock& clock);
server::Handler receive_handler(const master::LoginBonusRewards&& rewards,
                                const sim::Clock& clock) = delete;
server::Handler receive_handler(const master::LoginBonusRewards& rewards,
                                const sim::Clock&& clock) = delete;

}  // namespace ghost::login_bonus
