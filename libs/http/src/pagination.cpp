#include "ghost/http/pagination.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace ghost::http {
namespace {

Error out_of_range(std::string_view name, std::int64_t max) {
  return invalid_parameter(std::string(name) +
                           " must be an integer between 1 and " +
                           std::to_string(max));
}

// 数字だけの値を読む。空と、末尾の余り、あふれは失敗にする。
std::optional<std::int64_t> parse_digits(std::string_view text) {
  if (text.empty() ||
      !std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; })) {
    return std::nullopt;
  }
  std::int64_t value = 0;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

}  // namespace

std::variant<PageRequest, Error> parse_page_request(
    const QueryParameters& parameters, const PageLimits& limits) {
  PageRequest request{.page = 1, .page_size = limits.default_page_size};

  if (const auto it = parameters.find("page"); it != parameters.end()) {
    const auto value = parse_digits(it->second);
    if (!value || *value < 1) {
      return out_of_range("page", std::numeric_limits<std::int64_t>::max());
    }
    request.page = *value;
  }
  if (const auto it = parameters.find("page_size"); it != parameters.end()) {
    const auto value = parse_digits(it->second);
    if (!value || *value < 1 || *value > limits.max_page_size) {
      return out_of_range("page_size", limits.max_page_size);
    }
    request.page_size = *value;
  }

  // page >= 1、page_size >= 1 なので、割り算で比べればあふれない。
  if (request.page - 1 >
      std::numeric_limits<std::int64_t>::max() / request.page_size) {
    request.offset = std::nullopt;
  } else {
    request.offset = (request.page - 1) * request.page_size;
  }
  return request;
}

nlohmann::json make_page_body(nlohmann::json data, const PageRequest& request,
                              std::int64_t total_count) {
  return {{"data", std::move(data)},
          {"pagination",
           {{"page", request.page},
            {"page_size", request.page_size},
            {"total_count", total_count}}}};
}

}  // namespace ghost::http
