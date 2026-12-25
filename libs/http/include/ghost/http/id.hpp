#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "ghost/http/error.hpp"

namespace ghost::http {

// パスの変数などの ID を読む。1 以上で int64 に入る 10 進の整数だけを受ける。
// 符号、先頭の 0、空白など、数字のほかの文字があれば nullopt を返す。
[[nodiscard]] std::optional<std::int64_t> parse_id(std::string_view text);

// parse_id で読めなかったときの、400 の invalid_parameter。
// name は、パスの変数の名前。
[[nodiscard]] Error invalid_id(std::string_view name);

}  // namespace ghost::http
