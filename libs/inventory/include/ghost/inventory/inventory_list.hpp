#pragma once

#include "ghost/master/items.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::inventory {

// トークンのユーザーの所持品を返す処理を作る。
// アイテムの ID の昇順に、ページに分けて返す。
//
// クエリの category で種類を絞り込める。page と page_size も読む。
// 注入した遅延を待つのは、200 を返すときだけ。
// 待つ間は、ワーカーと DB の接続を使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
// items は作るときに読むだけなので、作ったあとに壊してよい。
[[nodiscard]] server::Handler inventory_list_handler(const master::Items& items,
                                                     const sim::Clock& clock);
server::Handler inventory_list_handler(const master::Items& items,
                                       const sim::Clock&& clock) = delete;

}  // namespace ghost::inventory
