#include "ghost/http/json_body.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ghost::http {
namespace {

using std::string_view_literals::operator""sv;

using Strings = std::vector<std::string>;

constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
constexpr auto kMax = std::numeric_limits<std::int64_t>::max();

std::string repeat(std::string_view text, std::size_t count) {
  std::string result;
  result.reserve(text.size() * count);
  for (std::size_t i = 0; i < count; ++i) {
    result += text;
  }
  return result;
}

// 誤りの文章。誤りがなければ空
std::string error_message(const JsonBody& body, UnknownFields unknown_fields) {
  const auto error = body.finish(unknown_fields);
  if (!error) {
    return "";
  }
  EXPECT_EQ(error->status, 400);
  EXPECT_EQ(error->code, "invalid_parameter");
  EXPECT_NE(error->message, "");
  return error->message;
}

// 知らない項目を無視したときの誤りの文章
std::string error_message(const JsonBody& body) {
  return error_message(body, UnknownFields::kIgnore);
}

TEST(JsonBodyTest, ReadsEachTypeOfField) {
  JsonBody body(R"({"i":-3,"j":4,"n":0.25,"m":1,"s":"a\u0000b",)"
                R"("t":"","l":["x","","x"],"e":[],"b":true,"c":false})");
  EXPECT_EQ(body.required_integer("i", -3, 5), -3);
  EXPECT_EQ(body.optional_integer("j", 0, 4), 4);
  EXPECT_EQ(body.optional_number("n", 0, 1), 0.25);
  EXPECT_EQ(body.optional_number("m", 0, 1), 1.0);
  EXPECT_EQ(body.required_string("s"), std::string("a\0b"sv));
  EXPECT_EQ(body.optional_string("t"), "");
  EXPECT_EQ(body.optional_strings("l"), (Strings{"x", "", "x"}));
  EXPECT_EQ(body.optional_strings("e"), Strings{});
  EXPECT_EQ(body.optional_boolean("b"), true);
  EXPECT_EQ(body.optional_boolean("c"), false);
  EXPECT_EQ(body.finish(UnknownFields::kReject), std::nullopt);
}

TEST(JsonBodyTest, ReturnsNulloptForMissingOptionalFields) {
  JsonBody body(" {} ");
  EXPECT_EQ(body.optional_integer("i", 1, 5), std::nullopt);
  EXPECT_EQ(body.optional_number("n", 1, 5), std::nullopt);
  EXPECT_EQ(body.optional_string("s"), std::nullopt);
  EXPECT_EQ(body.optional_strings("l"), std::nullopt);
  EXPECT_EQ(body.optional_boolean("b"), std::nullopt);
  EXPECT_EQ(body.finish(UnknownFields::kReject), std::nullopt);
}

TEST(JsonBodyTest, RejectsMissingRequiredFields) {
  JsonBody integer("{}");
  EXPECT_EQ(integer.required_integer("i", 1, 5), 1);
  EXPECT_EQ(error_message(integer), "i is required");
  JsonBody string("{}");
  EXPECT_EQ(string.required_string("s"), "");
  EXPECT_EQ(error_message(string), "s is required");
}

TEST(JsonBodyTest, RejectsBodyThatIsNotObject) {
  for (const std::string_view text : {"[]", "1", "null", R"("{}")", "[{}]"}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(error_message(JsonBody(text)),
              "request body must be a JSON object");
  }
}

TEST(JsonBodyTest, RejectsMalformedJson) {
  for (const std::string_view text :
       {""sv, " "sv, "{"sv, "}"sv, "{}x"sv, "{}{}"sv, "{'a':1}"sv, "{a:1}"sv,
        R"({"a":1,})"sv, R"({"a":01})"sv, R"({"a":+1})"sv, R"({"a":NaN})"sv,
        R"({"a":1e999})"sv, "{\"a\":\"\xff\"}"sv, "{} // a"sv, "{}\0"sv,
        "{}\0x"sv, "{\"a\":\"\0\"}"sv}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(error_message(JsonBody(text)), "request body is not valid JSON");
  }
}

TEST(JsonBodyTest, ReadsIntegersUpToLimitsOfInt64) {
  JsonBody body(R"({"min":-9223372036854775808,"max":9223372036854775807})");
  EXPECT_EQ(body.required_integer("min", kMin, kMax), kMin);
  EXPECT_EQ(body.required_integer("max", kMin, kMax), kMax);
  EXPECT_EQ(error_message(body), "");
}

TEST(JsonBodyTest, RejectsValuesThatAreNotInt64) {
  for (const std::string_view value :
       {"1.0", "1e0", "1E2", "0.5", R"("1")", "true", "null", "[1]", "{}",
        "9223372036854775808", "18446744073709551615", "18446744073709551616",
        "-9223372036854775809"}) {
    SCOPED_TRACE(value);
    const std::string text = R"({"i":)" + std::string(value) + "}";
    JsonBody optional(text);
    EXPECT_EQ(optional.optional_integer("i", kMin, kMax), std::nullopt);
    EXPECT_NE(error_message(optional), "");
    JsonBody required(text);
    EXPECT_EQ(required.required_integer("i", 7, kMax), 7);
    EXPECT_EQ(error_message(required),
              "i must be an integer from 7 to 9223372036854775807");
  }
}

TEST(JsonBodyTest, RejectsNumbersOutsideRange) {
  for (const std::string_view value : {"0", "4"}) {
    SCOPED_TRACE(value);
    const std::string text = R"({"v":)" + std::string(value) + "}";
    JsonBody integer(text);
    EXPECT_EQ(integer.optional_integer("v", 1, 3), std::nullopt);
    EXPECT_EQ(error_message(integer), "v must be an integer from 1 to 3");
    JsonBody number(text);
    EXPECT_EQ(number.optional_number("v", 1, 3.5), std::nullopt);
    EXPECT_EQ(error_message(number), "v must be a number from 1 to 3.5");
  }
}

TEST(JsonBodyTest, RejectsNumberAndStringOfOtherTypes) {
  for (const std::string_view value : {"true", "null", "[]", "{}"}) {
    SCOPED_TRACE(value);
    const std::string text = R"({"v":)" + std::string(value) + "}";
    JsonBody number(text);
    EXPECT_EQ(number.optional_number("v", 0, 1), std::nullopt);
    EXPECT_NE(error_message(number), "");
    JsonBody string(text);
    EXPECT_EQ(string.required_string("v"), "");
    EXPECT_EQ(error_message(string), "v must be a string");
    JsonBody optional_string(text);
    EXPECT_EQ(optional_string.optional_string("v"), std::nullopt);
    EXPECT_EQ(error_message(optional_string), "v must be a string");
  }
}

TEST(JsonBodyTest, RejectsArraysThatHoldOtherThanStrings) {
  for (const std::string_view value : {"null", R"("a")", "{}", R"({"a":"b"})",
                                       "[1]", R"(["a",null])", R"([["a"]])"}) {
    SCOPED_TRACE(value);
    JsonBody body(R"({"v":)" + std::string(value) + "}");
    EXPECT_EQ(body.optional_strings("v"), std::nullopt);
    EXPECT_EQ(error_message(body), "v must be an array of strings");
  }
}

TEST(JsonBodyTest, RejectsValuesThatAreNotBoolean) {
  for (const std::string_view value :
       {"null", "0", "1", R"("true")", "[]", "{}"}) {
    SCOPED_TRACE(value);
    JsonBody body(R"({"v":)" + std::string(value) + "}");
    EXPECT_EQ(body.optional_boolean("v"), std::nullopt);
    EXPECT_EQ(error_message(body), "v must be true or false");
  }
}

TEST(JsonBodyTest, LetsCallerDecideAboutUnknownFields) {
  JsonBody body(R"({"a":1,"b":{"c":[2]}})");
  EXPECT_EQ(body.required_integer("a", 0, 9), 1);
  EXPECT_EQ(body.finish(UnknownFields::kIgnore), std::nullopt);
  EXPECT_EQ(error_message(body, UnknownFields::kReject),
            R"(unexpected field "b" in request body)");
}

TEST(JsonBodyTest, RejectsDuplicateFieldsAnywhere) {
  for (const std::string_view text :
       {R"({"a":1,"a":1})", R"({"a":1,"b":2,"a":3})", R"({"a":1,"\u0061":1})",
        R"({"x":{"a":1,"a":2}})", R"({"x":[{"a":1,"a":2}]})"}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(error_message(JsonBody(text)),
              R"(duplicate field "a" in request body)");
  }
  // 別のオブジェクトの同じ名前は、重複ではない
  EXPECT_EQ(error_message(JsonBody(R"({"a":{"a":1},"b":[{"a":1},{"a":1}]})")),
            "");
}

TEST(JsonBodyTest, ReadsNestedObject) {
  JsonBody body(R"({"o":{"a":1},"e":{}})");
  auto object = body.optional_object("o");
  ASSERT_TRUE(object);
  EXPECT_EQ(object->required_integer("a", 0, 9), 1);
  EXPECT_EQ(object->finish(UnknownFields::kReject), std::nullopt);
  EXPECT_TRUE(body.optional_object("e"));
  EXPECT_FALSE(body.optional_object("none"));
  EXPECT_EQ(body.finish(UnknownFields::kReject), std::nullopt);
}

TEST(JsonBodyTest, NamesFieldsOfNestedObjectInMessages) {
  JsonBody body(R"({"o":{"a":10,"b":1}})");
  auto wrong = body.optional_object("o");
  ASSERT_TRUE(wrong);
  static_cast<void>(wrong->required_integer("a", 0, 9));
  EXPECT_EQ(error_message(*wrong), "o.a must be an integer from 0 to 9");
  auto missing = body.optional_object("o");
  ASSERT_TRUE(missing);
  static_cast<void>(missing->required_integer("c", 0, 9));
  EXPECT_EQ(error_message(*missing), "o.c is required");
  auto unknown = body.optional_object("o");
  ASSERT_TRUE(unknown);
  static_cast<void>(unknown->required_integer("a", 0, 99));
  EXPECT_EQ(error_message(*unknown, UnknownFields::kReject),
            R"(unexpected field "o.b" in request body)");
}

TEST(JsonBodyTest, RejectsValuesThatAreNotObject) {
  for (const std::string_view value : {"null", "0", R"("a")", "[]", "true"}) {
    SCOPED_TRACE(value);
    JsonBody body(R"({"v":)" + std::string(value) + "}");
    EXPECT_FALSE(body.optional_object("v"));
    EXPECT_EQ(error_message(body), "v must be an object");
  }
}

TEST(JsonBodyTest, KeepsFirstError) {
  JsonBody body(R"({"a":"x","c":1})");
  static_cast<void>(body.required_integer("a", 0, 1));
  static_cast<void>(body.required_string("b"));
  EXPECT_EQ(error_message(body, UnknownFields::kReject),
            "a must be an integer from 0 to 1");
}

TEST(JsonBodyTest, ShortensLongNamesInMessages) {
  const std::string name(100'000, 'n');
  const std::string field = "\"" + name + "\":1";
  const auto unknown =
      error_message(JsonBody("{" + field + "}"), UnknownFields::kReject);
  EXPECT_NE(unknown, "");
  EXPECT_LT(unknown.size(), 200U);
  EXPECT_LT(error_message(JsonBody("{" + field + "," + field + "}")).size(),
            200U);
}

TEST(JsonBodyTest, LimitsDepth) {
  const auto nested = [](std::size_t depth) {
    // 外側のオブジェクトで 1 段使う
    return R"({"a":)" + repeat("[", depth - 1) + repeat("]", depth - 1) + "}";
  };
  EXPECT_EQ(error_message(JsonBody(nested(kMaxJsonDepth))), "");
  EXPECT_EQ(error_message(JsonBody(nested(kMaxJsonDepth + 1))),
            "request body is nested too deeply");
}

TEST(JsonBodyTest, StopsAtDepthLimitForLargestBody) {
  constexpr std::size_t kSize = std::size_t{1024} * 1024;
  EXPECT_EQ(error_message(JsonBody(std::string(kSize, '['))),
            "request body is nested too deeply");
  EXPECT_EQ(error_message(JsonBody(repeat(R"({"":)", kSize / 4))),
            "request body is nested too deeply");
}

TEST(JsonBodyTest, LimitsNumberOfValues) {
  const auto with_values = [](std::size_t count) {
    // オブジェクトと配列と最後の 0 で 3 つ使う
    return R"({"a":[)" + repeat("0,", count - 3) + "0]}";
  };
  EXPECT_EQ(error_message(JsonBody(with_values(kMaxJsonValues))), "");
  EXPECT_EQ(error_message(JsonBody(with_values(kMaxJsonValues + 1))),
            "request body has too many values");
  // 中身が空の配列も数える
  EXPECT_EQ(error_message(
                JsonBody(R"({"a":[)" + repeat("[],", kMaxJsonValues) + "0]}")),
            "request body has too many values");
}

}  // namespace
}  // namespace ghost::http
