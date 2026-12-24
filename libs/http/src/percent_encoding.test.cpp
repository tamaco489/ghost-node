#include "ghost/http/percent_encoding.hpp"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace ghost::http {
namespace {

using std::string_view_literals::operator""sv;

TEST(PercentDecodeTest, DecodesValidText) {
  struct Case {
    std::string_view input;
    std::string_view expected;
  };
  for (const auto& [input, expected] : {
           Case{"", ""},
           Case{"abc", "abc"},
           Case{"%41b%43", "AbC"},
           Case{"%2f%2F", "//"},
           Case{"%aF%Fa", "\xaf\xfa"},
           Case{"a+b", "a+b"},
           Case{"%2B", "+"},
           // 復号した結果を、もう一度は復号しない
           Case{"%2541", "%41"},
           Case{"a%00b", "a\0b"sv},
           Case{"%0d%0A", "\r\n"},
           Case{"%E3%81%82", "\xe3\x81\x82"},
       }) {
    SCOPED_TRACE(input);
    EXPECT_EQ(percent_decode(input), std::string(expected));
  }
}

TEST(PercentDecodeTest, RejectsMalformedPercent) {
  for (const std::string_view input :
       {"%", "a%", "%4", "a%4", "%%41", "%zz", "%4z", "%z4", "%4%41", "%g0",
        "%0G", "%/0", "%:0", "%@0", "%`0", "% 1", "%+1", "%-1", "%0x"}) {
    SCOPED_TRACE(input);
    EXPECT_FALSE(percent_decode(input).has_value());
  }
}

TEST(PercentDecodeTest, DoesNotReadPastTheView) {
  EXPECT_FALSE(percent_decode("%41"sv.substr(0, 2)).has_value());
}

}  // namespace
}  // namespace ghost::http
