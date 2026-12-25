#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::auth {

// 本文の refresh_token のユーザーの、アクセストークンの期限を延ばす処理を作る。
//
// 注入した遅延は、DB を読んで決まる応答 (200、refresh_token_expired、ユーザーが
// いない unauthorized)
// を返すときに待つ。待つのはトランザクションを終えたあとで、
// 待つ間は、ワーカーと DB の接続を使わない。
// 本文の誤り (400) とトークンの形の誤り (unauthorized) は、DB
// を使わず、待たずに 返す。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler token_refresh_handler(const sim::Clock& clock);
server::Handler token_refresh_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::auth
