#include "ghost/http/query.hpp"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <variant>

namespace ghost::http {
namespace {

using std::string_view_literals::operator""sv;

TEST(ParseQueryTest, ReadsNamesAndValues) {
  struct Case {
    std::string_view query;
    QueryParameters expected;
  };
  for (const auto& [query, expected] : {
         Case{"", {}},
         Case{"a=1", {{"a", "1"}}},
         Case{"a=1&b=2", {{"a", "1"}, {"b", "2"}}},
         Case{"a", {{"a", ""}}},
         Case{"a=", {{"a", ""}}},
         Case{"=1", {{"", "1"}}},
         Case{"a=b=c", {{"a", "b=c"}}},
         Case{"&a=1&&b=2&", {{"a", "1"}, {"b", "2"}}},
         // 名前の大文字と小文字は区別する
         Case{"a=1&A=2", {{"a", "1"}, {"A", "2"}}},
         Case{"a=/?", {{"a", "/?"}}},
       }) {
    SCOPED_TRACE(query);
    const std::variant<QueryParameters, Error> result = parse_query(query);
    ASSERT_TRUE(std::holds_alternative<QueryParameters>(result));
    EXPECT_EQ(std::get<QueryParameters>(result), expected);
  }
}

TEST(ParseQueryTest, DecodesAfterSplitting) {
  const std::variant<QueryParameters, Error> result =
    parse_query("%61%3D=x%26y%3dz&b=1+2&c=%00");
  ASSERT_TRUE(std::holds_alternative<QueryParameters>(result));
  EXPECT_EQ(
    std::get<QueryParameters>(result),
    (QueryParameters{{"a=", "x&y=z"}, {"b", "1+2"}, {"c", std::string("\0"sv)}})
  );
}

TEST(ParseQueryTest, RejectsDuplicatesAndMalformedPercent) {
  for (const std::string_view query :
       {"a=1&a=2", "a=1&a=1", "a=1&b=2&a=3", "a&a", "a=1&%61=2", "=1&=2", "a=%",
        "a=%4", "a=%zz", "%=1", "%zz=1", "a=1&b=%", "%"}) {
    SCOPED_TRACE(query);
    const std::variant<QueryParameters, Error> result = parse_query(query);
    ASSERT_TRUE(std::holds_alternative<Error>(result));
    const auto& error = std::get<Error>(result);
    EXPECT_EQ(error.status, 400);
    EXPECT_EQ(error.code, "invalid_parameter");
    EXPECT_NE(error.message, "");
    EXPECT_TRUE(error_response(error).keep_alive);
  }
}

}  // namespace
}  // namespace ghost::http
