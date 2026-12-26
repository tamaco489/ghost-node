#pragma once

#include <algorithm>
#include <charconv>
#include <concepts>
#include <cstddef>
#include <optional>
#include <string_view>
#include <system_error>

namespace ghost::http {

// 文字の判定は、ロケールで結果が変わる <cctype> を使わない。

[[nodiscard]] bool is_digit(char c);

// 数字だけの値を読む。先頭の 0 は受ける。
// 空、符号や空白などの数字以外、T に入らない値は、nullopt を返す。
template <std::integral T>
[[nodiscard]] std::optional<T> parse_digits(std::string_view text) {
  // from_chars は、符号付きの型では負の数も読めてしまう
  if (!std::ranges::all_of(text, is_digit)) {
    return std::nullopt;
  }
  T value = 0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const auto [parsed_end, error] = std::from_chars(begin, end, value);
  if (error != std::errc{} || parsed_end != end) {
    return std::nullopt;
  }
  return value;
}

// 空でなく、token の文字だけか。メソッドとヘッダーの名前に使う。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-5.6.2
[[nodiscard]] bool is_token(std::string_view text);

// ヘッダーの値に使える文字だけか。タブを除く制御文字を断る。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-5.5
[[nodiscard]] bool is_field_value(std::string_view text);

// HTTP-version は DIGIT "." DIGIT で、大文字だけ。
// DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-2.3
[[nodiscard]] bool is_http_version(std::string_view text);

// 空白、制御文字、ASCII の外、フラグメントを断る。
[[nodiscard]] bool is_target(std::string_view text);

// uri-host [ ":" port ] の形か。ホスト名は空でもよい。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-7.2
[[nodiscard]] bool is_host(std::string_view text);

// ASCII の大文字と小文字を区別せずに比べる。
[[nodiscard]] bool equals_ignore_case(std::string_view a, std::string_view b);

// 前後のスペースとタブを除く。
[[nodiscard]] std::string_view trim_whitespace(std::string_view text);

// カンマ区切りの要素を順に渡す。空の要素は読み飛ばす。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-5.6.1
template <typename Function>
void for_each_element(std::string_view list, Function function) {
  while (!list.empty()) {
    const std::size_t comma = std::min(list.find(','), list.size());
    const std::string_view element = trim_whitespace(list.substr(0, comma));
    if (!element.empty()) {
      function(element);
    }
    list.remove_prefix(std::min(comma + 1, list.size()));
  }
}

}  // namespace ghost::http
