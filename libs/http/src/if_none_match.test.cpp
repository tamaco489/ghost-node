#include "ghost/http/if_none_match.hpp"

#include <gtest/gtest.h>

#include <string>

namespace ghost::http {
namespace {

constexpr std::string_view kTag = "\"abc123abc123\"";

TEST(IfNoneMatch, MatchesSameTag) {
  EXPECT_TRUE(if_none_match_matches(kTag, kTag));
  EXPECT_TRUE(if_none_match_matches("  \"abc123abc123\" \t", kTag));
}

TEST(IfNoneMatch, IgnoresWeakPrefix) {
  EXPECT_TRUE(if_none_match_matches("W/\"abc123abc123\"", kTag));
}

TEST(IfNoneMatch, MatchesAnyOfMultipleTags) {
  EXPECT_TRUE(if_none_match_matches("\"a\", \"abc123abc123\",\"b\"", kTag));
  EXPECT_TRUE(if_none_match_matches("\"a\" , \"b\", \"abc123abc123\"", kTag));
  EXPECT_FALSE(if_none_match_matches("\"a\", \"b\"", kTag));
}

TEST(IfNoneMatch, MatchesAsterisk) {
  EXPECT_TRUE(if_none_match_matches("*", kTag));
  EXPECT_TRUE(if_none_match_matches(" * ", kTag));
  EXPECT_TRUE(if_none_match_matches("\"a\", *", kTag));
}

TEST(IfNoneMatch, DoesNotMatchOtherValues) {
  for (const std::string value :
       {"", " ", ",", "\"abc123abc12\"", "\"ABC123ABC123\"", "abc123abc123",
        "\"abc123abc123", "abc123abc123\"", "\"\"", "**",
        "\"a\"\"abc123abc123\""}) {
    SCOPED_TRACE("[" + value + "]");
    EXPECT_FALSE(if_none_match_matches(value, kTag));
  }
}

}  // namespace
}  // namespace ghost::http
