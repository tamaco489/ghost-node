#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "ghost/http/error.hpp"

namespace ghost::limited_item {

// 限定アイテムの状態に合わないときの、409 の code。
inline http::Error conflict(std::string code, std::int64_t id,
                            const std::string& reason) {
  return {.status = 409,
          .code = std::move(code),
          .message = "limited item " + std::to_string(id) + " is " + reason};
}

}  // namespace ghost::limited_item
