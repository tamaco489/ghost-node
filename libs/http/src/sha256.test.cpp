#include "ghost/http/sha256.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace ghost::http {
namespace {

// DOC: https://csrc.nist.gov/projects/cryptographic-standards-and-guidelines/example-values
TEST(Sha256, MatchesPublishedExamples) {
  EXPECT_EQ(sha256_hex("abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  // 56 バイト。長さが同じブロックに入らず、2 ブロックになる
  EXPECT_EQ(
      sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

// 期待する値は、sha256sum で計算したもの。
TEST(Sha256, MatchesOtherImplementationAroundBlockBoundaries) {
  const std::vector<std::pair<std::size_t, std::string>> cases = {
      {0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
      {55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
      {56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
      {63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34"},
      {64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
      {65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0"},
      {1'000'000,
       "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"}};
  for (const auto& [length, expected] : cases) {
    SCOPED_TRACE(length);
    EXPECT_EQ(sha256_hex(std::string(length, 'a')), expected);
  }
}

// 本文は日本語を含む。0x80 以上のバイトを負の数として読まないかを見る。
TEST(Sha256, ReadsBytesAsUnsigned) {
  EXPECT_EQ(sha256_hex("お知らせ"),
            "897af7996788d57640f5cf4270cbfbbc115ea8fd6bef3bd4d3de348a7abe9cef");
}

}  // namespace
}  // namespace ghost::http
