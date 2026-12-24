#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <variant>

#include "ghost/http/error.hpp"

namespace ghost::http {

// 復号した名前と値。値に入りうる文字は、percent_decode と同じ。
using QueryParameters = std::map<std::string, std::string, std::less<>>;

// `?` を除いたクエリ文字列を、`&` と最初の `=` で分けてから復号する。
//
// - `=` のない部分は、値が空の名前として読む
// - `&` が続くときなどの、空の部分は読み飛ばす
// - 復号した名前の重複と、壊れた `%` は、400 の invalid_parameter にする
[[nodiscard]] std::variant<QueryParameters, Error> parse_query(
    std::string_view query);

}  // namespace ghost::http
