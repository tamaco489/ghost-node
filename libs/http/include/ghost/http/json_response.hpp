#pragma once

#include <nlohmann/json_fwd.hpp>

#include "ghost/http/response_writer.hpp"

namespace ghost::http {

// JSON の本文を持つ応答を作る。
// UTF-8 として壊れた文字列は、例外にせず、壊れた所を U+FFFD に置き換える。
[[nodiscard]] Response json_response(int status, const nlohmann::json& body);

}  // namespace ghost::http
