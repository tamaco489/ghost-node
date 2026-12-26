#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::admin {

// GET /admin/state の処理を作る。次のものを返す。
// 時刻、最後に入れたシード、すべての呼び出し先の障害、
// 既定から変えたエンドポイントの遅延。
// それぞれの形は、設定を変える管理用の処理の応答と同じにする。
//
// 読むだけなので、fail_next の残りの回数は減らず、乱数の列も進まない。
// 引数は、処理より長く生きている必要がある。
[[nodiscard]] server::Handler settings_handler(
    const sim::AdjustableClock& clock, const sim::Random& random,
    const sim::Injection& injection);

}  // namespace ghost::admin
