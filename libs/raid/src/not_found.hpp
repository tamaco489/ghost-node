#pragma once

#include <cstdint>
#include <string>

#include "ghost/http/error.hpp"

namespace ghost::raid {

// レイドがないときの、404 の raid_not_found。
inline http::Error not_found(std::int64_t id) {
  return {.status = 404,
          .code = "raid_not_found",
          .message = "raid " + std::to_string(id) + " was not found"};
}

}  // namespace ghost::raid
