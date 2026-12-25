#pragma once

#include <cstdint>
#include <string>

#include "ghost/http/error.hpp"

namespace ghost::limited_item {

// 限定アイテムがないときの、404 の limited_item_not_found。
inline http::Error not_found(std::int64_t id) {
  return {.status = 404,
          .code = "limited_item_not_found",
          .message = "limited item " + std::to_string(id) + " was not found"};
}

}  // namespace ghost::limited_item
