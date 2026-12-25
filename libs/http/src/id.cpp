#include "ghost/http/id.hpp"

#include <charconv>
#include <format>
#include <system_error>

namespace ghost::http {

std::optional<std::int64_t> parse_id(std::string_view text) {
  // from_chars は、負の数と先頭の 0 を読めてしまう
  if (text.empty() || text.front() < '1' || text.front() > '9') {
    return std::nullopt;
  }
  std::int64_t id = 0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const auto [parsed_end, error] = std::from_chars(begin, end, id);
  if (error != std::errc{} || parsed_end != end) {
    return std::nullopt;
  }
  return id;
}

Error invalid_id(std::string_view name) {
  return invalid_parameter(
      std::format("{} must be an integer greater than or equal to 1", name));
}

}  // namespace ghost::http
