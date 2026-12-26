#include "ghost/http/percent_encoding.hpp"

#include <cstddef>

#include "syntax.hpp"

namespace ghost::http {
namespace {

std::optional<unsigned> hex_value(char c) {
  if (is_digit(c)) {
    return static_cast<unsigned>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return static_cast<unsigned>(c - 'a' + 10);
  }
  if (c >= 'A' && c <= 'F') {
    return static_cast<unsigned>(c - 'A' + 10);
  }
  return std::nullopt;
}

}  // namespace

std::optional<std::string> percent_decode(std::string_view text) {
  std::string output;
  output.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '%') {
      output.push_back(text[i]);
      continue;
    }
    if (text.size() - i < 3) {
      return std::nullopt;
    }
    const std::optional<unsigned> high = hex_value(text[i + 1]);
    const std::optional<unsigned> low = hex_value(text[i + 2]);
    if (!high || !low) {
      return std::nullopt;
    }
    output.push_back(static_cast<char>(*high * 16 + *low));
    i += 2;
  }
  return output;
}

}  // namespace ghost::http
