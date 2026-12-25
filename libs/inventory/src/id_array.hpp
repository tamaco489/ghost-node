#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ghost::inventory {

// 整数を並べた PostgreSQL の配列の文字列 ({1001,1002})。
// db::Value は配列を扱わないので、文字列で渡し、SQL の中で変換する。
// DOC: https://www.postgresql.org/docs/18/arrays.html
inline std::string to_array_text(const std::vector<std::int64_t>& values) {
  std::string array = "{";
  for (const std::int64_t value : values) {
    if (array.size() > 1) {
      array += ',';
    }
    array += std::to_string(value);
  }
  array += '}';
  return array;
}

}  // namespace ghost::inventory
