#pragma once

#include <cstdint>
#include <string>

#include "support/http_client.hpp"

namespace ghost::scenario {

// user_id のユーザーのトークンを付けたリクエスト。
[[nodiscard]] HttpRequest authorized_request(std::int64_t user_id,
                                             std::string method,
                                             std::string path,
                                             std::string body = {});

// authorized_request に、Content-Type: application/json を付けたもの。
[[nodiscard]] HttpRequest authorized_json_request(std::int64_t user_id,
                                                  std::string method,
                                                  std::string path,
                                                  std::string body);

// request から、トークンだけを外したもの。
[[nodiscard]] HttpRequest without_token(HttpRequest request);

}  // namespace ghost::scenario
