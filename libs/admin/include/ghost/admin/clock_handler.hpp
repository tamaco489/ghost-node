#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/adjustable_clock.hpp"

namespace ghost::admin {

// PUT /admin/clock の処理を作る。
// clock を止めるか、進めるか、実時間に戻し、設定したあとの時刻を返す。
// 設定できる時刻の範囲は、src/date_time.hpp にある。
//
// clock は、処理より長く生きている必要がある。
// clock をほかから変えるときも、ループのスレッドで変える。
// 範囲を確かめてから進めるまでの間に、ほかの変更が挟まらないようにするため。
[[nodiscard]] server::Handler clock_handler(sim::AdjustableClock& clock);

}  // namespace ghost::admin
