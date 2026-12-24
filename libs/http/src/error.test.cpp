#include "ghost/http/error.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <variant>

namespace ghost::http {
namespace {

TEST(ErrorResponseTest, HasCodeAndMessageInBody) {
  const auto response = error_response({.status = 405,
                                        .code = "method_not_allowed",
                                        .message = "not \"allowed\"",
                                        .headers = {{"Allow", "GET, POST"}}});
  EXPECT_EQ(response.status, 405);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(
      response.body,
      R"({"error":{"code":"method_not_allowed","message":"not \"allowed\""}})");
  ResponseWriter writer;
  EXPECT_NE(writer.serialize(response, std::chrono::system_clock::time_point{})
                .find("\r\nAllow: GET, POST\r\n"),
            std::string::npos);
}

TEST(ErrorResponseTest, DoesNotThrowOnInvalidUtf8) {
  std::string body;
  ASSERT_NO_THROW(
      body = error_response(
                 {.status = 400, .code = "invalid", .message = "bad \xff"})
                 .body);
  EXPECT_EQ(nlohmann::json::parse(body)["error"]["message"],
            "bad \xef\xbf\xbd");
}

TEST(ErrorResponseTest, ClosesConnectionByStatusAndCode) {
  struct Case {
    int status;
    std::string code;
    bool keep_alive;
  };
  for (const auto& [status, code, keep_alive] : {
           Case{400, "bad_request", false},
           Case{411, "length_required", false},
           Case{413, "body_too_large", false},
           Case{414, "uri_too_long", false},
           Case{431, "headers_too_large", false},
           Case{505, "http_version_not_supported", false},
           Case{400, "invalid_parameter", true},
           Case{401, "unauthorized", true},
           Case{404, "route_not_found", true},
           Case{405, "method_not_allowed", true},
           Case{409, "conflict", true},
           Case{429, "too_many_requests", true},
           Case{500, "internal_error", true},
           Case{501, "method_not_implemented", true},
           Case{503, "unavailable", true},
       }) {
    SCOPED_TRACE(status);
    SCOPED_TRACE(code);
    EXPECT_EQ(
        error_response({.status = status, .code = code, .message = "message"})
            .keep_alive,
        keep_alive);
  }
}

// 解析器が実際に返すエラーを、すべて応答に変える。
TEST(ErrorResponseTest, ConvertsEveryParseError) {
  struct Case {
    std::string input;
    int status;
    std::string code;
  };
  std::set<std::string> messages;
  for (const auto& [input, status, code] : {
           Case{"\n", 400, "bad_request"},
           Case{"POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: "
                "chunked\r\n\r\n",
                411, "length_required"},
           Case{"POST / HTTP/1.1\r\nHost: a\r\nContent-Length: "
                "99999999\r\n\r\n",
                413, "body_too_large"},
           Case{std::string(kMaxHeadSize, 'a'), 414, "uri_too_long"},
           Case{"GET / HTTP/1.1\r\nA: " + std::string(kMaxHeadSize, 'a'), 431,
                "headers_too_large"},
           Case{"GET / HTTP/1.0\r\n", 505, "http_version_not_supported"},
       }) {
    SCOPED_TRACE(code);
    RequestParser parser;
    const auto output = parser.parse(input);
    ASSERT_TRUE(std::holds_alternative<ParseError>(output.result));
    const auto error = to_error(std::get<ParseError>(output.result));
    const auto response = error_response(error);
    EXPECT_EQ(response.status, status);
    EXPECT_FALSE(response.keep_alive);
    EXPECT_EQ(response.content_type, "application/json");
    EXPECT_NE(error.message, "");
    EXPECT_EQ(nlohmann::json::parse(response.body),
              nlohmann::json(
                  {{"error", {{"code", code}, {"message", error.message}}}}));
    messages.insert(error.message);
  }
  // どれも、違う理由が読める
  EXPECT_EQ(messages.size(), 6U);
}

}  // namespace
}  // namespace ghost::http
