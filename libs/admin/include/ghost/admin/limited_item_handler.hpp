#pragma once

#include "ghost/server/handler.hpp"

namespace ghost::admin {

// PUT /admin/limited-items/{limited_item_id} の処理。限定アイテムの在庫、価格、
// 販売期間の現在の値を変え、設定したあとの値を返す。初期値は変えない。
[[nodiscard]] server::Step change_limited_item(
    const server::ExchangePtr& exchange);

}  // namespace ghost::admin
