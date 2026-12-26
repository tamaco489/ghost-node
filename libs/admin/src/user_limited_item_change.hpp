#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/limited_item/user_status.hpp"

namespace ghost::admin {

// 本文の limited_items の 1 つ。状態は、まだ確かめていない。
struct LimitedItemInput {
  std::int64_t limited_item_id;
  std::string status;
};

// body の limited_items を読む。なければ空の配列を返す。
// 書いたものだけを変えるので、空の配列と区別しない。
// 誤りは body が覚えるので、値を使う前に body.finish() を呼ぶ。
[[nodiscard]] std::vector<LimitedItemInput> read_limited_items(
    http::JsonBody& body);

// 状態と重複を確かめ、変えたあとの状態にする。
// 誤りがあれば、400 の invalid_parameter を返す。
// 限定アイテムがあるかは、DB を読むまで分からない。
[[nodiscard]] std::variant<std::vector<limited_item::UserStatus>, http::Error>
to_user_items(const std::vector<LimitedItemInput>& inputs);

}  // namespace ghost::admin
