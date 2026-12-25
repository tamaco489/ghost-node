#include "request_identity.hpp"

#include <gtest/gtest.h>

#include <string>

namespace ghost::idempotency {
namespace {

TEST(IdempotencyKeyFormat, AcceptsOneTo64PrintableCharacters) {
  EXPECT_FALSE(is_valid_key(""));
  EXPECT_TRUE(is_valid_key("a"));
  EXPECT_TRUE(is_valid_key(std::string(64, 'a')));
  EXPECT_FALSE(is_valid_key(std::string(65, 'a')));
}

TEST(IdempotencyKeyFormat, RejectsCharactersOutsideVisibleAscii) {
  EXPECT_TRUE(is_valid_key("a\x21"));
  EXPECT_TRUE(is_valid_key("a\x7e"));
  EXPECT_FALSE(is_valid_key("a\x20"));
  EXPECT_FALSE(is_valid_key("a\x7f"));
  EXPECT_FALSE(is_valid_key("a\x80"));
  EXPECT_FALSE(is_valid_key(std::string("a\0", 2)));
}

http::Request make_request() {
  http::Request request;
  request.method = "POST";
  request.path = "/v1/a";
  request.body = "{}";
  return request;
}

TEST(IdempotencyRequestHash, IsSha256OfMethodPathAndBody) {
  // 期待する値は、printf 'POST\n/v1/a\n{}' | sha256sum で計算したもの
  EXPECT_EQ(request_hash(make_request()),
            "a82fc93487dd48e9f2cca4b6c3cad7c33685e5911701e630499fb02126fae7c9");
}

TEST(IdempotencyRequestHash, ChangesWithAnySinglePart) {
  const http::Request base = make_request();
  const std::string hash = request_hash(base);
  EXPECT_EQ(request_hash(base), hash);

  http::Request method = base;
  method.method = "PUT";
  EXPECT_NE(request_hash(method), hash);
  http::Request path = base;
  path.path = "/v1/b";
  EXPECT_NE(request_hash(path), hash);
  http::Request body = base;
  body.body = "{ }";
  EXPECT_NE(request_hash(body), hash);
}

}  // namespace
}  // namespace ghost::idempotency
