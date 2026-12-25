#include "ghost/http/id.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string_view>

namespace ghost::http {
namespace {

using std::string_view_literals::operator""sv;

TEST(Id, ParsesPositiveIntegers) {
  EXPECT_EQ(parse_id("1"), 1);
  EXPECT_EQ(parse_id("1001"), 1001);
  EXPECT_EQ(parse_id("9223372036854775807"), 9'223'372'036'854'775'807);
}

TEST(Id, RejectsOtherText) {
  for (const std::string_view text :
       {""sv, "0"sv, "-1"sv, "+1"sv, "01"sv, " 1"sv, "1 "sv, "1a"sv, "1.0"sv,
        "abc"sv, "0x1"sv, "１"sv, "1\0"sv, "9223372036854775808"sv,
        "100000000000000000000000000000"sv}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(parse_id(text), std::nullopt);
  }
}

TEST(Id, ExplainsWhichParameterIsInvalid) {
  const Error error = invalid_id("item_id");
  EXPECT_EQ(error.status, 400);
  EXPECT_EQ(error.code, "invalid_parameter");
  EXPECT_EQ(error.message,
            "item_id must be an integer greater than or equal to 1");
}

}  // namespace
}  // namespace ghost::http
