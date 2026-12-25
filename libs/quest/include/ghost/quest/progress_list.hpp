#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::quest {

// トークンのユーザーの進行中のクエストを、`data` に入れて返す処理を作る。
// なければ `data` を空にする。
// 注入した遅延を待つのは、200 を返すときだけ。待つ間は、ワーカーと DB の接続を
// 使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler progress_list_handler(const sim::Clock& clock);
server::Handler progress_list_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::quest
