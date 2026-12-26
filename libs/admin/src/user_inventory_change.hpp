#pragma once

#include <optional>
#include <vector>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/master/items.hpp"

namespace ghost::admin {

// body の inventory を読む。なければ nullopt を返す。
// 誤りは body が覚えるので、値を使う前に body.finish() を呼ぶ。
[[nodiscard]] std::optional<std::vector<inventory::NewSlot>> read_inventory(
  http::JsonBody& body
);

// 数が正しいかを確かめ、誤りがあれば、400 の invalid_parameter を返す。
// マスターにないアイテムは、ここでは誤りにしない。
// ユーザーがいない 404 を先に返すため。
[[nodiscard]] std::optional<http::Error> check_slots(
  const std::vector<inventory::NewSlot>& slots,
  const master::Items& items
);

}  // namespace ghost::admin
