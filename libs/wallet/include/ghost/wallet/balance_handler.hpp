#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::wallet {

// トークンのユーザーの通貨の残高を返す処理を作る。
// 注入した遅延を待つのは、200 を返すときだけ。
// 待つ間は、ワーカーと DB の接続を使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler balance_handler(const sim::Clock& clock);
server::Handler balance_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::wallet
