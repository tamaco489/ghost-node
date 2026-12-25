#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::user {

// トークンのユーザーの、今のスタミナを返す処理を作る。回復は、認証に使った時刻
// までを計算する。DB の値は変えない。
// 注入した遅延を待つのは、200 を返すときだけ。待つ間は、ワーカーと DB の接続を
// 使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler stamina_handler(const sim::Clock& clock);
server::Handler stamina_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::user
