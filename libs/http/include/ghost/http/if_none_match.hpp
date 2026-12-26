#pragma once

#include <string_view>

namespace ghost::http {

// If-None-Match の値が、etag と一致するか。
// GET の条件付きリクエストの比較で使う。
// 弱い ETag の接頭辞 (W/) は無視して、中身だけを比べる。
//
// - 値は、コンマで区切った複数の ETag。どれか 1 つが合えば一致する
// - `*` は、etag があれば一致する
// - 形が壊れた要素は、一致しない
//
// etag には、引用符を含めた値 (例: "abc123abc123") を渡す。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-13.1.2
[[nodiscard]] bool if_none_match_matches(std::string_view header_value,
                                         std::string_view etag);

}  // namespace ghost::http
