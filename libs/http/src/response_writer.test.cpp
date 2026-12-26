#include "ghost/http/response_writer.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>
#include <string>

namespace ghost::http {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using std::chrono::system_clock;

// 1994-11-06 08:49:37 UTC
constexpr system_clock::time_point kNow{seconds{784111777}};

std::string serialize(const Response& response) {
  ResponseWriter writer;
  return writer.serialize(response, kNow);
}

TEST(ResponseWriterTest, SerializesAllParts) {
  const Response response{.status = 200,
                          .content_type = "application/json",
                          .headers = {{"X-Id", "1"}, {"X-Id", "2"}},
                          .body = "{}"};
  EXPECT_EQ(serialize(response),
            "HTTP/1.1 200 OK\r\n"
            "Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n"
            "Content-Length: 2\r\n"
            "Content-Type: application/json\r\n"
            "X-Id: 1\r\n"
            "X-Id: 2\r\n"
            "\r\n"
            "{}");
}

TEST(ResponseWriterTest, SerializesEmptyBodyWithLengthZero) {
  EXPECT_EQ(serialize({.status = 404}),
            "HTTP/1.1 404 Not Found\r\n"
            "Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n"
            "Content-Length: 0\r\n"
            "\r\n");
}

TEST(ResponseWriterTest, WritesReasonPhraseForBadGateway) {
  EXPECT_EQ(serialize({.status = 502}),
            "HTTP/1.1 502 Bad Gateway\r\n"
            "Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n"
            "Content-Length: 0\r\n"
            "\r\n");
}

TEST(ResponseWriterTest, OmitsBodyAndLengthWhenStatusHasNoBody) {
  const std::string rest =
      "Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n"
      "ETag: \"a\"\r\n"
      "\r\n";
  Response response{.status = 204,
                    .content_type = "text/plain",
                    .headers = {{"ETag", "\"a\""}},
                    .body = "ignored"};
  EXPECT_EQ(serialize(response), "HTTP/1.1 204 No Content\r\n" + rest);
  response.status = 304;
  EXPECT_EQ(serialize(response), "HTTP/1.1 304 Not Modified\r\n" + rest);
}

TEST(ResponseWriterTest, KeepsLengthWhenOmittingBody) {
  EXPECT_EQ(serialize({.status = 405,
                       .content_type = "text/plain",
                       .body = "abc",
                       .omit_body = true}),
            "HTTP/1.1 405 Method Not Allowed\r\n"
            "Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n"
            "Content-Length: 3\r\n"
            "Content-Type: text/plain\r\n"
            "\r\n");
}

TEST(ResponseWriterTest, AddsConnectionCloseOnlyWhenClosing) {
  Response response{.status = 400, .keep_alive = false};
  EXPECT_NE(serialize(response).find("\r\nConnection: close\r\n"),
            std::string::npos);
  response.keep_alive = true;
  EXPECT_EQ(serialize(response).find("Connection"), std::string::npos);
}

TEST(ResponseWriterTest, KeepsStatusLineValidForUnknownStatus) {
  // 理由の文がなくても、ステータスの後ろの空白は要る
  EXPECT_TRUE(serialize({.status = 299}).starts_with("HTTP/1.1 299 \r\n"));
}

TEST(ResponseWriterTest, UpdatesDateEverySecond) {
  ResponseWriter writer;
  const auto date_at = [&writer](system_clock::time_point now) {
    const auto output = writer.serialize({}, now);
    const auto start = output.find("Date: ") + 6;
    return output.substr(start, output.find("\r\n", start) - start);
  };
  EXPECT_EQ(date_at(kNow), "Sun, 06 Nov 1994 08:49:37 GMT");
  EXPECT_EQ(date_at(kNow + milliseconds{999}), "Sun, 06 Nov 1994 08:49:37 GMT");
  EXPECT_EQ(date_at(kNow + seconds{1}), "Sun, 06 Nov 1994 08:49:38 GMT");
  // 時刻の補正で戻ったとき
  EXPECT_EQ(date_at(kNow), "Sun, 06 Nov 1994 08:49:37 GMT");
  // うるう日と、1 桁の値
  EXPECT_EQ(date_at(system_clock::time_point{seconds{1709168645}}),
            "Thu, 29 Feb 2024 01:04:05 GMT");
}

TEST(ResponseWriterTest, RejectsHeaderInjection) {
  for (const std::string& value :
       {std::string("a\r\nX: b"), std::string("a\nb"), std::string("a\rb"),
        std::string("a\0b", 3)}) {
    SCOPED_TRACE(testing::PrintToString(value));
    EXPECT_THROW(serialize({.headers = {{"X", value}}}), std::invalid_argument);
    EXPECT_THROW(serialize({.content_type = value}), std::invalid_argument);
  }
  for (const std::string name : {"", "X Y", "X:", "X\r\nY"}) {
    SCOPED_TRACE(testing::PrintToString(name));
    EXPECT_THROW(serialize({.headers = {{name, "a"}}}), std::invalid_argument);
  }
}

TEST(ResponseWriterTest, RejectsHeadersItAddsItself) {
  for (const std::string name : {"Date", "content-length", "Content-Type",
                                 "CONNECTION", "Transfer-Encoding"}) {
    SCOPED_TRACE(name);
    EXPECT_THROW(serialize({.headers = {{name, "1"}}}), std::invalid_argument);
  }
}

TEST(ResponseWriterTest, RejectsStatusOutOfRange) {
  for (const int status : {-1, 0, 100, 199, 600}) {
    SCOPED_TRACE(status);
    EXPECT_THROW(serialize({.status = status}), std::invalid_argument);
  }
}

}  // namespace
}  // namespace ghost::http
