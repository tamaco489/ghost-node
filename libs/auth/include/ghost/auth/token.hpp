#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ghost::auth {

// トークンの形が違えば、どの parse も std::nullopt を返す。
// user_id は 1 以上の整数で、符号、先頭の 0、前後の余分な文字を認めない。

// `Bearer user-{user_id}` を読む。
[[nodiscard]] std::optional<std::int64_t> parse_authorization(
    std::string_view value);

// `refresh-{user_id}` を読む。
[[nodiscard]] std::optional<std::int64_t> parse_refresh_token(
    std::string_view token);

// `user-{user_id}` を作る。
[[nodiscard]] std::string make_access_token(std::int64_t user_id);

// `refresh-{user_id}` を作る。
[[nodiscard]] std::string make_refresh_token(std::int64_t user_id);

}  // namespace ghost::auth
