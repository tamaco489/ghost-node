#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::inventory {

// パスの item_uid の枠を、数量ごと捨てる処理を作る。
// 成功なら、本文のない 204 を返す。
// 枠がないか、ほかのユーザーの枠なら 404 の item_not_found を返す。
// 注入した遅延は、204 と 404 で、確定したあとに待つ。400 と 401 では待たない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler discard_handler(const sim::Clock& clock);
server::Handler discard_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::inventory
