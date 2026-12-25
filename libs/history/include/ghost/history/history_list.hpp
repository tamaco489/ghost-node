#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::history {

// トークンのユーザーの履歴を、新しい順にページに分けて返す処理を作る。
//
// クエリの type で種類を絞り込める。page と page_size も読む。
// 注入した遅延は、ページ番号を件数として渡し、200 を返すときだけ待つ。
// 待つ間は、ワーカーと DB の接続を使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler history_list_handler(const sim::Clock& clock);
server::Handler history_list_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::history
