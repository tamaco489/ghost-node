#pragma once

#include <string>
#include <string_view>

#include "ghost/http/request_parser.hpp"

namespace ghost::idempotency {

// Idempotency-Key に使える値か。1〜64 文字の、空白を除く ASCII の印字文字。
[[nodiscard]] bool is_valid_key(std::string_view key);

// 同じリクエストかを比べるための、メソッド、パス、本文の SHA-256。
// 受け取ったバイト列のまま計算する。
// そのため、JSON のキーの順や空白が違えば、違う値になる。
[[nodiscard]] std::string request_hash(const http::Request& request);

}  // namespace ghost::idempotency
