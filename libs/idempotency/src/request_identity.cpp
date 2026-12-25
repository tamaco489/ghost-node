#include "request_identity.hpp"

#include <algorithm>
#include <cstddef>

#include "ghost/http/sha256.hpp"

namespace ghost::idempotency {
namespace {

constexpr std::size_t kMaxKeyLength = 64;

}  // namespace

bool is_valid_key(std::string_view key) {
  return !key.empty() && key.size() <= kMaxKeyLength &&
         std::ranges::all_of(key, [](char c) { return c >= '!' && c <= '~'; });
}

std::string request_hash(const http::Request& request) {
  // メソッドとパスに改行は入らないので、区切りの場所は 1 つに決まる
  return http::sha256_hex(request.method + "\n" + request.path + "\n" +
                          request.body);
}

}  // namespace ghost::idempotency
