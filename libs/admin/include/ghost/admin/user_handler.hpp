#pragma once

#include "ghost/server/handler.hpp"

namespace ghost::admin {

// PUT /admin/users/{user_id} の処理。
// ユーザーのトークンの期限、通貨、スタミナを変え、変えたあとの状態を返す。
// 返すスタミナは、回復を計算しない DB の値。
[[nodiscard]] server::Step change_user(const server::ExchangePtr& exchange);

}  // namespace ghost::admin
