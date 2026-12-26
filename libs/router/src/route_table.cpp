#include "ghost/router/route_table.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

#include "ghost/http/percent_encoding.hpp"

namespace ghost::router {
namespace {

// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-9.1
// DOC: https://www.rfc-editor.org/rfc/rfc5789.html#section-2
constexpr std::array<std::string_view, 9> kStandardMethods = {
    "GET",     "HEAD",    "POST",  "PUT",  "DELETE",
    "CONNECT", "OPTIONS", "TRACE", "PATCH"};

bool is_standard_method(std::string_view method) {
  return std::ranges::find(kStandardMethods, method) != kStandardMethods.end();
}

// `/` で始まるパスから、次の `/` の手前までを取り出し、path を続きに進める。
std::string_view take_segment(std::string_view& path) {
  path.remove_prefix(1);
  const auto segment = path.substr(0, path.find('/'));
  path.remove_prefix(segment.size());
  return segment;
}

}  // namespace

void RouteTable::add(std::string_view method, std::string_view pattern) {
  if (!is_standard_method(method)) {
    throw std::invalid_argument("route method is not a standard method");
  }
  auto segments = parse_pattern(pattern);
  const bool is_duplicate =
      std::ranges::any_of(routes_, [&](const Route& route) {
        return route.method == method &&
               is_same_shape(route.segments, segments);
      });
  if (is_duplicate) {
    throw std::invalid_argument("route is already registered");
  }
  routes_.push_back(
      {std::string(method), std::string(pattern), std::move(segments)});
}

std::variant<RouteTable::Match, RouteError> RouteTable::match(
    const http::Request& request) const {
  const std::string& method = request.method;
  const std::string& path = request.path;
  if (!http::percent_decode(path)) {
    return RouteError{{.status = 400,
                       .code = "bad_request",
                       .message = "malformed percent-encoding in path"}};
  }
  if (!is_standard_method(method)) {
    return RouteError{{.status = 501,
                       .code = "method_not_implemented",
                       .message = "method is not implemented"}};
  }

  std::vector<std::string_view> values;
  // メソッドだけが違ったルート
  std::vector<std::string_view> allowed_methods;
  std::string_view allowed_pattern;
  for (std::size_t index = 0; index < routes_.size(); ++index) {
    const Route& route = routes_[index];
    if (!match_path(route.segments, path, values)) {
      continue;
    }
    if (route.method != method) {
      if (allowed_methods.empty()) {
        allowed_pattern = route.pattern;
      }
      // 形の違うルートが同じパスに合うと、同じメソッドが 2 回出る
      if (std::ranges::find(allowed_methods, route.method) ==
          allowed_methods.end()) {
        allowed_methods.emplace_back(route.method);
      }
      continue;
    }

    PathParameters parameters;
    auto value = values.begin();
    for (const auto& segment : route.segments) {
      if (segment.is_variable) {
        // 壊れた `%` がないことは、パスの全体で確かめてある
        parameters.emplace(segment.text,
                           http::percent_decode(*value).value_or(""));
        ++value;
      }
    }
    return Match{index, route.pattern, std::move(parameters)};
  }

  if (allowed_methods.empty()) {
    return RouteError{{.status = 404,
                       .code = "route_not_found",
                       .message = "no route matches the path"}};
  }
  std::string allow;
  for (const auto allowed : allowed_methods) {
    allow.append(allow.empty() ? "" : ", ").append(allowed);
  }
  return RouteError{{.status = 405,
                     .code = "method_not_allowed",
                     .message = "method is not allowed for this path",
                     .headers = {{"Allow", std::move(allow)}}},
                    std::string(allowed_pattern)};
}

std::vector<RouteTable::RouteName> RouteTable::routes() const {
  std::vector<RouteName> names;
  names.reserve(routes_.size());
  for (const Route& route : routes_) {
    names.push_back({route.method, route.pattern});
  }
  return names;
}

std::vector<RouteTable::Segment> RouteTable::parse_pattern(
    std::string_view pattern) {
  if (!pattern.starts_with('/')) {
    throw std::invalid_argument("route pattern must start with a slash");
  }
  // これらを含む形は、届いたパスに決して合わない
  const bool has_invalid_character = std::ranges::any_of(pattern, [](char c) {
    return c <= ' ' || c > '~' || c == '?' || c == '#';
  });
  if (has_invalid_character || !http::percent_decode(pattern)) {
    throw std::invalid_argument("route pattern has an invalid character");
  }
  std::vector<Segment> segments;
  while (!pattern.empty()) {
    auto text = take_segment(pattern);
    const bool is_variable =
        text.size() > 2 && text.starts_with('{') && text.ends_with('}');
    if (is_variable) {
      text = text.substr(1, text.size() - 2);
    }
    if (text.find_first_of("{}") != std::string_view::npos) {
      throw std::invalid_argument("route pattern has an invalid variable");
    }
    const bool is_duplicate =
        is_variable && std::ranges::any_of(segments, [text](const Segment& s) {
          return s.is_variable && s.text == text;
        });
    if (is_duplicate) {
      throw std::invalid_argument("route pattern has a duplicate variable");
    }
    segments.push_back({std::string(text), is_variable});
  }
  return segments;
}

bool RouteTable::is_same_shape(const std::vector<Segment>& a,
                               const std::vector<Segment>& b) {
  return std::ranges::equal(a, b, [](const Segment& x, const Segment& y) {
    return x.is_variable == y.is_variable &&
           (x.is_variable || x.text == y.text);
  });
}

bool RouteTable::match_path(const std::vector<Segment>& segments,
                            std::string_view path,
                            std::vector<std::string_view>& values) {
  values.clear();
  for (const auto& segment : segments) {
    // OPTIONS の `*` も、ここで外れる
    if (!path.starts_with('/')) {
      return false;
    }
    const auto text = take_segment(path);
    if (!segment.is_variable) {
      if (text != segment.text) {
        return false;
      }
      continue;
    }
    if (text.empty()) {
      return false;
    }
    values.push_back(text);
  }
  return path.empty();
}

}  // namespace ghost::router
