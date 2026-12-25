#pragma once

#include "ghost/server/handler.hpp"

namespace ghost::admin {

// PUT /admin/users/{user_id} の処理。ユーザーのトークンの期限を変え、設定した
// あとの状態を返す。
[[nodiscard]] server::Step change_user(const server::ExchangePtr& exchange);

}  // namespace ghost::admin
