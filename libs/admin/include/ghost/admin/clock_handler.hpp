#pragma once

#include <chrono>

#include "ghost/server/handler.hpp"
#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::admin {

// 設定できる時刻は、kClockBegin 以上 kClockEnd 未満。
//
// - DB の timestamptz (紀元前 4713 年〜294276 年) に、余裕を持って入る
// - 1970 年より前は、使う場面がなく、負の数の丸めの誤りを招くだけなので断る
// - 応答の日時は年を 4 桁で書く。offset のあと実時間と同じ速さで進む分と、
//   今の時刻に足して作る期限が、9999 年を超えないように、1000 年空ける
inline constexpr sim::Clock::TimePoint kClockBegin =
    std::chrono::sys_days{std::chrono::year{1970} / 1 / 1};
inline constexpr sim::Clock::TimePoint kClockEnd =
    std::chrono::sys_days{std::chrono::year{9000} / 1 / 1};

// PUT /admin/clock の処理を作る。clock を止めるか、進めるか、実時間に戻し、
// 設定したあとの時刻を返す。
//
// clock は、処理より長く生きている必要がある。clock をほかから変えるときも、
// ループのスレッドで変える。範囲を確かめてから進めるまでの間に、ほかの変更が
// 挟まらないようにするため。
[[nodiscard]] server::Handler clock_handler(sim::AdjustableClock& clock);

}  // namespace ghost::admin
