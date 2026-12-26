#include "ghost/http/pagination.hpp"

#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "syntax.hpp"

namespace ghost::http {
namespace {

Error out_of_range(std::string_view name, std::int64_t max) {
  return invalid_parameter(
    std::string(name) + " must be an integer between 1 and " +
    std::to_string(max)
  );
}

}  // namespace

std::variant<PageRequest, Error> parse_page_request(
  const QueryParameters& parameters,
  const PageLimits& limits
) {
  PageRequest request{.page = 1, .page_size = limits.default_page_size};

  if (const QueryParameters::const_iterator it = parameters.find("page");
      it != parameters.end()) {
    const std::optional<std::int64_t> value =
      parse_digits<std::int64_t>(it->second);
    if (!value || *value < 1) {
      return out_of_range("page", std::numeric_limits<std::int64_t>::max());
    }
    request.page = *value;
  }
  if (const QueryParameters::const_iterator it = parameters.find("page_size");
      it != parameters.end()) {
    const std::optional<std::int64_t> value =
      parse_digits<std::int64_t>(it->second);
    if (!value || *value < 1 || *value > limits.max_page_size) {
      return out_of_range("page_size", limits.max_page_size);
    }
    request.page_size = *value;
  }

  request.offset = std::nullopt;
  // page >= 1、page_size >= 1 なので、割り算で比べればあふれない。
  if (request.page - 1 <=
      std::numeric_limits<std::int64_t>::max() / request.page_size) {
    request.offset = (request.page - 1) * request.page_size;
  }
  return request;
}

nlohmann::json make_page_body(
  nlohmann::json data,
  const PageRequest& request,
  std::int64_t total_count
) {
  return {
    {"data", std::move(data)},
    {"pagination",
     {{"page", request.page},
      {"page_size", request.page_size},
      {"total_count", total_count}}}
  };
}

}  // namespace ghost::http
