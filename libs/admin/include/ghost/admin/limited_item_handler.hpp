#pragma once

#include "ghost/server/handler.hpp"

namespace ghost::admin {

// PUT /admin/limited-items/{limited_item_id} の処理を作る。
// 限定アイテムの在庫、価格、販売期間の現在の値を変える。
// 応答は、設定したあとの値。初期値は変えない。
[[nodiscard]] server::Handler limited_item_handler();

}  // namespace ghost::admin
