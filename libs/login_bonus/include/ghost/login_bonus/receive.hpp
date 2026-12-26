#pragma once

#include "ghost/master/login_bonus_rewards.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::login_bonus {

// トークンのユーザーが、その日のログインボーナスを受け取る処理を作る。
//
// まだ受け取っていないかを先に読む。
// 受け取っていないときだけ、遅延を待ってから受け取る。
// 待つ間は、ロックも、ワーカーも、DB の接続も使わない。
// 同じユーザーが同時に送ると、待ったのに受け取れないことがある。
//
// rewards と clock は、参照を持ち続ける。
// そのため、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler receive_handler(
    const master::LoginBonusRewards& rewards, const sim::Clock& clock);
server::Handler receive_handler(const master::LoginBonusRewards&& rewards,
                                const sim::Clock& clock) = delete;
server::Handler receive_handler(const master::LoginBonusRewards& rewards,
                                const sim::Clock&& clock) = delete;

}  // namespace ghost::login_bonus
