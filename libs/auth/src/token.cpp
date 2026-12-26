#include "ghost/auth/token.hpp"

#include <algorithm>

#include "ghost/http/id.hpp"

namespace ghost::auth {
namespace {

constexpr std::string_view kAccessPrefix = "user-";
constexpr std::string_view kRefreshPrefix = "refresh-";

std::optional<std::int64_t> parse_token(std::string_view token,
                                        std::string_view prefix) {
  if (!token.starts_with(prefix)) {
    return std::nullopt;
  }
  token.remove_prefix(prefix.size());
  return http::parse_id(token);
}

}  // namespace

std::optional<std::int64_t> parse_authorization(std::string_view value) {
  // 認証方式の名前は、大文字と小文字を区別しない。
  // トークンとの間には、1 つ以上のスペースが入る。
  // DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-11.1
  // DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-11.4
  constexpr std::string_view kScheme = "bearer";
  const auto scheme = value.substr(0, value.find(' '));
  // ASCII では、0x20 を立てて小文字になるのは、その文字の大文字と小文字だけ
  if (!std::ranges::equal(scheme, kScheme, [](char actual, char expected) {
        return (actual | 0x20) == expected;
      })) {
    return std::nullopt;
  }
  value.remove_prefix(scheme.size());
  value.remove_prefix(std::min(value.find_first_not_of(' '), value.size()));
  return parse_token(value, kAccessPrefix);
}

std::optional<std::int64_t> parse_refresh_token(std::string_view token) {
  return parse_token(token, kRefreshPrefix);
}

std::string make_access_token(std::int64_t user_id) {
  return std::string(kAccessPrefix) + std::to_string(user_id);
}

std::string make_refresh_token(std::int64_t user_id) {
  return std::string(kRefreshPrefix) + std::to_string(user_id);
}

}  // namespace ghost::auth
