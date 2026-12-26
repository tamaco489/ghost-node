#include "ghost/http/sha256.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>

// コメントの番号は、仕様 (FIPS 180-4) の節の番号。
// DOC: https://csrc.nist.gov/pubs/fips/180-4/upd1/final
namespace ghost::http {
namespace {

constexpr std::size_t kBlockSize = 64;
// 最後のブロックの末尾に置く、メッセージの長さのバイト数
constexpr std::size_t kLengthSize = 8;

using Words = std::array<std::uint32_t, 8>;

// 4.2.2 の定数
constexpr std::array<std::uint32_t, 64> kRoundConstants{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

// 5.3.3 の初期値
constexpr Words kInitialHash{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                             0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

// 5.1.1 のパディング。
// 0x80、0 の列、ビットで数えた長さ (ビッグエンディアン) を足して、
// ブロックの倍数にする。
std::string pad(std::string_view message) {
  std::string padded(message);
  padded.push_back('\x80');
  while (padded.size() % kBlockSize != kBlockSize - kLengthSize) {
    padded.push_back('\0');
  }
  const std::uint64_t bits = std::uint64_t{message.size()} * 8;
  for (std::size_t i = 0; i < kLengthSize; ++i) {
    padded.push_back(static_cast<char>(bits >> (56 - 8 * i) & 0xff));
  }
  return padded;
}

// 6.2.2 の 1 ブロック分の計算。変数の名前は、仕様に合わせる。
void add_block(Words& hash, std::string_view block) {
  std::array<std::uint32_t, 64> w{};
  for (std::size_t i = 0; i < kBlockSize; ++i) {
    w.at(i / 4) = w.at(i / 4) << 8 | static_cast<unsigned char>(block.at(i));
  }
  for (std::size_t t = 16; t < w.size(); ++t) {
    const std::uint32_t x = w.at(t - 15);
    const std::uint32_t y = w.at(t - 2);
    const std::uint32_t sigma0 = std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3);
    const std::uint32_t sigma1 =
        std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10);
    w.at(t) = sigma1 + w.at(t - 7) + sigma0 + w.at(t - 16);
  }

  auto [a, b, c, d, e, f, g, h] = hash;
  for (std::size_t t = 0; t < w.size(); ++t) {
    const std::uint32_t sum1 =
        std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
    const std::uint32_t ch = (e & f) ^ (~e & g);
    const std::uint32_t t1 = h + sum1 + ch + kRoundConstants.at(t) + w.at(t);
    const std::uint32_t sum0 =
        std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const std::uint32_t t2 = sum0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }

  const Words added{a, b, c, d, e, f, g, h};
  for (std::size_t i = 0; i < hash.size(); ++i) {
    hash.at(i) += added.at(i);
  }
}

}  // namespace

std::string sha256_hex(std::string_view message) {
  const std::string padded = pad(message);
  Words hash = kInitialHash;
  for (std::size_t i = 0; i < padded.size(); i += kBlockSize) {
    add_block(hash, std::string_view(padded).substr(i, kBlockSize));
  }
  std::string hex;
  for (const std::uint32_t word : hash) {
    hex += std::format("{:08x}", word);
  }
  return hex;
}

}  // namespace ghost::http
