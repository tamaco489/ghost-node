#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::admin {

// PUT /admin/raids/{raid_id} の処理。
// レイドの最大 HP と残り HP を、本文の値に設定し、設定したあとの値を返す。
// 残り HP が 0 なら、討伐者なしの討伐済みにし、日時を clock の現在時刻にする。
// 1 以上なら、討伐の記録を消して active に戻す。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler raid_handler(const sim::Clock& clock);
server::Handler raid_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::admin
