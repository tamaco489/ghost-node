#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::auth {

// 本文の refresh_token のユーザーの、アクセストークンの期限を延ばす処理を作る。
//
// 注入した遅延を待つのは、DB を読んで決まる応答だけ。
// - 待つ: 200、refresh_token_expired、ユーザーがいない unauthorized
// - 待たない: 本文の誤り (400)、トークンの形の誤り (unauthorized)。
//   DB も使わない
// 待つのはトランザクションを終えたあとで、ワーカーと DB の接続を使わない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler token_refresh_handler(const sim::Clock& clock);
server::Handler token_refresh_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::auth
