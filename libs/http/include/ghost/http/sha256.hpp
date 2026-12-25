#pragma once

#include <string>
#include <string_view>

namespace ghost::http {

// message の SHA-256 を、小文字の 16 進の 64 文字で返す。
// 応答の本文やリクエストが同じかを見分けるために使う。認証や署名には使わない。
[[nodiscard]] std::string sha256_hex(std::string_view message);

}  // namespace ghost::http
