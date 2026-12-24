#pragma once

#include <string_view>

namespace ghost::http {

// 文字の判定は、ロケールで結果が変わる <cctype> を使わない。

[[nodiscard]] bool is_digit(char c);

// 空でなく、token の文字だけか。メソッドとヘッダーの名前に使う。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-5.6.2
[[nodiscard]] bool is_token(std::string_view text);

// ヘッダーの値に使える文字だけか。タブを除く制御文字を断る。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-5.5
[[nodiscard]] bool is_field_value(std::string_view text);

// ASCII の大文字と小文字を区別せずに比べる。
[[nodiscard]] bool equals_ignore_case(std::string_view a, std::string_view b);

// 前後のスペースとタブを除く。
[[nodiscard]] std::string_view trim_whitespace(std::string_view text);

}  // namespace ghost::http
