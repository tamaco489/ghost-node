#include "ghost/http/query.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>

#include "ghost/http/percent_encoding.hpp"

namespace ghost::http {

std::variant<QueryParameters, Error> parse_query(std::string_view query) {
  QueryParameters parameters;
  while (!query.empty()) {
    const std::size_t end = std::min(query.find('&'), query.size());
    const std::string_view part = query.substr(0, end);
    query.remove_prefix(std::min(end + 1, query.size()));
    if (part.empty()) {
      continue;
    }
    const std::size_t name_end = std::min(part.find('='), part.size());
    std::optional<std::string> name = percent_decode(part.substr(0, name_end));
    std::optional<std::string> value =
      percent_decode(part.substr(std::min(name_end + 1, part.size())));
    if (!name || !value) {
      return invalid_parameter("malformed percent-encoding in query");
    }
    if (!parameters.try_emplace(std::move(*name), std::move(*value)).second) {
      return invalid_parameter("duplicate query parameter");
    }
  }
  return parameters;
}

}  // namespace ghost::http
