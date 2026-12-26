#pragma once

#include <string>
#include <variant>

#include "ghost/http/error.hpp"

namespace ghost::test_support {

// Error の code を返す。成功していれば空。
template <typename T>
[[nodiscard]] std::string code_of(const std::variant<T, http::Error>& result) {
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? "" : error->code;
}

}  // namespace ghost::test_support
