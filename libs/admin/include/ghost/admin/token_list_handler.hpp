#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::admin {

// GET /admin/tokens の処理を作る。
// ユーザーのアクセストークンと期限を、user_id の昇順に、ページに分けて返す。
//
// - status は valid、expired、all (既定)。
//   アクセストークンの期限で分ける。
//   今 (clock から 1 回だけ読む) が期限以上なら expired
// - page は 1 以上、page_size は 1〜10000 (既定 1000)
// - 最後のページを超えたときは、空の data を返す
// - 件数と一覧は別々に読むので、間に更新が入ると、ずれることがある
//
// clock は、処理より長く生きている必要がある。
[[nodiscard]] server::Handler token_list_handler(const sim::Clock& clock);
server::Handler token_list_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::admin
