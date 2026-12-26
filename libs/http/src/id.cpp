#include "ghost/http/id.hpp"

#include <format>

#include "syntax.hpp"

namespace ghost::http {

std::optional<std::int64_t> parse_id(std::string_view text) {
  // 先頭の 0 を断る。1 以上でない 0 そのものも、ここで外れる
  if (text.starts_with('0')) {
    return std::nullopt;
  }
  return parse_digits<std::int64_t>(text);
}

Error invalid_id(std::string_view name) {
  return invalid_parameter(
    std::format("{} must be an integer greater than or equal to 1", name)
  );
}

}  // namespace ghost::http
