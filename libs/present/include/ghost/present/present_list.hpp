#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::present {

// トークンのユーザーの、受け取っていないプレゼントを返す処理を作る。
// 新しい順に、ページに分けて返す。
// 期限が切れたものは、返さず、件数にも入れない。
//
// クエリの page と page_size を読む。
// 注入した遅延を待つのは、200 を返すときだけ。
// 待つ間は、ワーカーと DB の接続を使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler present_list_handler(const sim::Clock& clock);
server::Handler present_list_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::present
