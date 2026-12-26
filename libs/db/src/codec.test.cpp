#include "codec.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

using namespace std::chrono_literals;
using namespace std::string_view_literals;

TEST(CodecTest, EncodesIntegersInNetworkByteOrder) {
  const EncodedValue value = encode(Value(0x01020304));
  EXPECT_EQ(value.type, kIntOid);
  EXPECT_EQ(value.bytes, "\x01\x02\x03\x04"sv);

  const EncodedValue negative = encode(Value(std::int64_t{-2}));
  EXPECT_EQ(negative.type, kBigintOid);
  EXPECT_EQ(negative.bytes, "\xff\xff\xff\xff\xff\xff\xff\xfe"sv);
}

TEST(CodecTest, CountsTimestampFromYear2000) {
  const Timestamp epoch = std::chrono::sys_days{2000y / 1 / 1};
  const EncodedValue value = encode(Value(epoch + 1us));
  EXPECT_EQ(value.type, kTimestamptzOid);
  EXPECT_EQ(value.bytes, "\0\0\0\0\0\0\0\x01"sv);
}

TEST(CodecTest, KeepsTypeOfNull) {
  const EncodedValue value = encode(Value(std::optional<std::string>()));
  EXPECT_EQ(value.type, kTextOid);
  EXPECT_FALSE(value.bytes.has_value());

  const Value decoded = decode(kBigintOid, std::nullopt);
  EXPECT_EQ(decoded.get_optional<std::int64_t>(), std::nullopt);
}

TEST(CodecTest, RejectsUnsupportedType) {
  constexpr TypeOid kBoolOid = 16;
  EXPECT_THROW((void)decode(kBoolOid, "\x01"sv), ValueError);
  EXPECT_THROW((void)decode(kBoolOid, std::nullopt), ValueError);
}

TEST(CodecTest, RejectsWrongLength) {
  EXPECT_THROW((void)decode(kIntOid, "\x01"sv), ValueError);
  EXPECT_THROW((void)decode(kBigintOid, "\0\0\0\x01"sv), ValueError);
}

TEST(CodecTest, RejectsTimestampOutOfRange) {
  constexpr std::string_view kInfinity = "\x7f\xff\xff\xff\xff\xff\xff\xff"sv;
  constexpr std::string_view kNegativeInfinity = "\x80\0\0\0\0\0\0\0"sv;
  // infinity ではないが、1970 年からの値に直すとあふれる
  constexpr std::string_view kTooLarge = "\x7f\xff\xff\xff\xff\xff\xff\xfe"sv;
  EXPECT_THROW((void)decode(kTimestamptzOid, kInfinity), ValueError);
  EXPECT_THROW((void)decode(kTimestamptzOid, kTooLarge), ValueError);
  EXPECT_THROW((void)decode(kTimestamptzOid, kNegativeInfinity), ValueError);
  EXPECT_THROW((void)encode(Value(Timestamp::min())), ValueError);
}

}  // namespace
}  // namespace ghost::db
