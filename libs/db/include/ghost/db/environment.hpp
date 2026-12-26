#pragma once

#include <functional>

#include "ghost/db/connection.hpp"

namespace ghost::db {

// 環境変数の値を返す。なければ nullptr を返す。
using Environment = std::function<const char*(const char* name)>;

// 接続先を、次の環境変数から読む。
// GHOST_DB_HOST、GHOST_DB_PORT、GHOST_DB_USER、GHOST_DB_PASSWORD、
// GHOST_DB_NAME。
//
// ないか空のものがあれば、
// その名前をすべて入れた std::invalid_argument を投げる。
// ポートが 1 から 65535 の整数でないときも同じ例外を投げる。
// どちらの文章にも、値は入れない。
[[nodiscard]] ConnectionOptions connection_options_from(
    const Environment& environment);

}  // namespace ghost::db
