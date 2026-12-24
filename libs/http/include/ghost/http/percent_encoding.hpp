#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ghost::http {

// `%XX` を復号する。`+` は空白に変えない。
// `%` の後ろに 16 進の数字が 2 つなければ、std::nullopt を返す。
//
// 復号した値には、NUL、改行、UTF-8 として壊れたバイト列も入りうる。
// C の文字列、ヘッダー、ログに渡す前に、使える文字だけかを確かめる。
// DOC: https://www.rfc-editor.org/rfc/rfc3986.html#section-2.1
[[nodiscard]] std::optional<std::string> percent_decode(std::string_view text);

}  // namespace ghost::http
