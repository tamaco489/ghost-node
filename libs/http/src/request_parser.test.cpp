#include "ghost/http/request_parser.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#include <sanitizer/allocator_interface.h>
#endif

namespace ghost::http {
namespace {

std::string describe(const Request& request) {
  std::string text = std::format(
    "{}|{}|{}|{}", request.method, request.path, request.query,
    request.keep_alive ? "keep" : "close"
  );
  for (const auto& [name, value] : request.headers) {
    text += std::format("|{}={}", name, value);
  }
  return text + "|" + request.body;
}

std::string describe(const ParseError& error) {
  return "error|" + std::to_string(error.status) + "|" + error.code;
}

// 使われなかったバイト列を貯めて渡し直す、受信側の代わり。
class Receiver {
 public:
  // 届いたバイト列を足し、続きが要るところまで取り出す。
  // 続くエラーは 1 回だけ記録する。
  void receive(std::string_view bytes) {
    unused_ += bytes;
    while (true) {
      const auto [consumed, result] = parser_.parse(unused_);
      ASSERT_LE(consumed, unused_.size());
      unused_.erase(0, consumed);
      if (const auto* request = std::get_if<Request>(&result)) {
        EXPECT_FALSE(parser_.in_progress());
        results_.push_back(describe(*request));
        continue;
      }
      if (const auto* expect = std::get_if<ExpectContinue>(&result)) {
        EXPECT_TRUE(parser_.in_progress());
        results_.push_back("continue|" + describe(expect->head));
        continue;
      }
      // 受信側に残らない
      EXPECT_EQ(unused_, "");
      if (const auto* error = std::get_if<ParseError>(&result)) {
        EXPECT_FALSE(parser_.in_progress());
        const std::string text = describe(*error);
        if (results_.empty() || results_.back() != text) {
          results_.push_back(text);
        }
      }
      return;
    }
  }

  [[nodiscard]] const std::vector<std::string>& results() const {
    return results_;
  }
  [[nodiscard]] bool in_progress() const { return parser_.in_progress(); }

 private:
  RequestParser parser_;
  std::string unused_;
  std::vector<std::string> results_;
};

std::vector<std::string> parse(std::string_view input) {
  Receiver receiver;
  receiver.receive(input);
  return receiver.results();
}

std::vector<std::string> parse_by_byte(std::string_view input) {
  Receiver receiver;
  for (std::size_t i = 0; i < input.size(); ++i) {
    receiver.receive(input.substr(i, 1));
  }
  return receiver.results();
}

// 1 件だけ取り出せたリクエストを返す。違えば、テストを失敗にして空を返す。
Request parse_one(std::string_view input) {
  RequestParser parser;
  ParseResult result = parser.parse(input).result;
  if (auto* request = std::get_if<Request>(&result)) {
    return std::move(*request);
  }
  ADD_FAILURE() << "リクエストを取り出せない: " << input.substr(0, 200);
  return {};
}

// 入力がこのエラーだけになることを確かめる。
// まとめて渡したときと、1 バイトずつ渡したときの両方で確かめる。
void expect_error(std::string_view input, int status, std::string_view code) {
  SCOPED_TRACE(testing::PrintToString(input.substr(0, 200)));
  const std::vector<std::string> expected = {
    "error|" + std::to_string(status) + "|" + std::string(code)
  };
  EXPECT_EQ(parse(input), expected);
  EXPECT_EQ(parse_by_byte(input), expected);
}

void expect_bad_request(std::string_view input) {
  expect_error(input, 400, "bad_request");
}

std::string with_headers(std::string_view headers) {
  return "POST / HTTP/1.1\r\nHost: a\r\n" + std::string(headers) + "\r\n";
}

std::string with_target(std::string_view target) {
  return "GET " + std::string(target) + " HTTP/1.1\r\nHost: a\r\n\r\n";
}

// リクエスト行からヘッダーの終わりまでが、ちょうど size バイトになる。
std::string with_long_target(std::size_t size) {
  const std::size_t base = with_target("/").size();
  return with_target("/" + std::string(size - base, 'x'));
}

std::string with_long_header(std::size_t size) {
  const std::size_t base = with_headers("X: \r\n").size();
  return with_headers("X: " + std::string(size - base, 'x') + "\r\n");
}

TEST(RequestParserTest, ParsesAllParts) {
  const std::string body("a\r\n\0\r\nb", 8);
  const Request request = parse_one(
    "POST /a/b%20c?x=1&y=?2 HTTP/1.1\r\n"
    "Host: example.com:18080\r\n"
    "X-Empty:\r\n"
    "X-Space: \t a b\t \r\n"
    "Content-Length: 8\r\n"
    "\r\n" +
    body
  );

  EXPECT_EQ(request.method, "POST");
  EXPECT_EQ(request.path, "/a/b%20c");
  EXPECT_EQ(request.query, "x=1&y=?2");
  EXPECT_EQ(request.body, body);
  EXPECT_TRUE(request.keep_alive);
  ASSERT_EQ(request.headers.size(), 4U);
  EXPECT_EQ(request.headers[2].name, "X-Space");
  EXPECT_EQ(request.headers[2].value, "a b");

  ASSERT_NE(request.find_header("x-EMPTY"), nullptr);
  EXPECT_EQ(*request.find_header("x-EMPTY"), "");
  EXPECT_EQ(request.find_header("X-Missing"), nullptr);
}

// 空行、本文、Expect、連続したリクエスト、エラーを 1 つの入力に入れる。
// どこで切れても同じ結果になることを見る。
TEST(RequestParserTest, ResultDoesNotDependOnSplit) {
  const std::string input =
    "\r\nPOST /first?q=1 HTTP/1.1\r\nHost: a\r\nContent-Length: 6\r\n\r\n"
    "x\r\n\r\ny"
    "PUT /2 HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\n"
    "Content-Length: 3\r\n\r\nabc"
    "GET /third HTTP/1.1\r\nHost: a\r\n\r\n"
    "GET /bad HTTP/1.1\r\nHost : a\r\n\r\n"
    "GET /ignored HTTP/1.1\r\nHost: a\r\n\r\n";
  const std::vector<std::string> expected = {
    "POST|/first|q=1|keep|Host=a|Content-Length=6|x\r\n\r\ny",
    "continue|PUT|/2||keep|Host=a|Expect=100-continue|Content-Length=3|",
    "PUT|/2||keep|Host=a|Expect=100-continue|Content-Length=3|abc",
    "GET|/third||keep|Host=a|",
    "error|400|bad_request",
  };

  EXPECT_EQ(parse(input), expected);
  EXPECT_EQ(parse_by_byte(input), expected);
  for (std::size_t i = 0; i <= input.size(); ++i) {
    SCOPED_TRACE(i);
    Receiver receiver;
    receiver.receive(std::string_view(input).substr(0, i));
    receiver.receive(std::string_view(input).substr(i));
    EXPECT_EQ(receiver.results(), expected);
  }
}

// [0, bound) の値を、偏らないように返す。
std::size_t below(std::mt19937_64& random, std::size_t bound) {
  const std::uint64_t limit = random.max() - random.max() % bound;
  while (true) {
    const std::uint64_t value = random();
    if (value < limit) {
      return static_cast<std::size_t>(value % bound);
    }
  }
}

// 正しいリクエストと断片をつなぎ、ときどき 1 バイトを書き換える。
std::string random_input(std::mt19937_64& random) {
  static const std::vector<std::string> kParts = {
    "GET /a?b=c HTTP/1.1\r\nHost: a\r\n\r\n",
    "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\na\r\n\r\n",
    with_headers("Expect: 100-continue\r\nContent-Length: 3\r\n") + "abc",
    "GET / HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n",
    "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n",
    "GET / HTTP/1.0\r\n\r\n",
    with_long_target(kMaxHeadSize),
    with_long_target(kMaxHeadSize + 1),
    with_long_header(kMaxHeadSize),
    with_long_header(kMaxHeadSize + 1),
    "GET / HTTP/1.1\r\n",
    "Host: a\r\n",
    "\r\n",
    "\r",
    "\n",
    "x",
  };
  // 正しいリクエストを多くして、2 件目より後ろも確かめる
  constexpr std::size_t kValidParts = 3;
  std::string input;
  const std::size_t count = 1 + below(random, 5);
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t bound =
      below(random, 3) == 0 ? kParts.size() : kValidParts;
    input += kParts[below(random, bound)];
  }
  if (below(random, 3) == 0) {
    input[below(random, input.size())] = static_cast<char>(below(random, 256));
  }
  return input;
}

TEST(RequestParserTest, RandomInputDoesNotDependOnSplit) {
  constexpr std::uint64_t kSeed = 20250101;
  constexpr int kRounds = 3000;
  std::mt19937_64 random(kSeed);
  std::map<std::string, int> kinds;
  for (int round = 0; round < kRounds; ++round) {
    SCOPED_TRACE(round);
    const std::string input = random_input(random);
    const std::vector<std::string> expected = parse(input);

    Receiver receiver;
    // 細かい分割と粗い分割の両方を作る
    const std::size_t max_size = std::size_t{1} << below(random, 13);
    for (std::size_t start = 0; start < input.size();) {
      const std::size_t size = 1 + below(random, max_size);
      receiver.receive(std::string_view(input).substr(start, size));
      start += size;
    }
    ASSERT_EQ(receiver.results(), expected) << testing::PrintToString(input);

    for (const std::string& result : expected) {
      const bool is_error = result.starts_with("error|");
      ++kinds[is_error ? result : result.substr(0, result.find('|'))];
    }
  }
  // 偏った入力だけになっていないこと
  for (const std::string kind :
       {"GET", "POST", "continue", "error|400|bad_request",
        "error|411|length_required", "error|414|uri_too_long",
        "error|431|headers_too_large",
        "error|505|http_version_not_supported"}) {
    EXPECT_GT(kinds[kind], 0) << kind;
  }
}

TEST(RequestParserTest, ConsumesOnlyOneRequest) {
  const std::string first =
    "POST /1 HTTP/1.1\r\nHost: a\r\nContent-Length: 2\r\n\r\nab";
  const std::string second = "GET /2 HTTP/1.1\r\nHost: b\r\n\r\n";
  std::string input = first + second;
  RequestParser parser;

  const ParseOutput first_output = parser.parse(input);
  EXPECT_EQ(first_output.consumed, first.size());
  const ParseOutput second_output =
    parser.parse(std::string_view(input).substr(first_output.consumed));
  EXPECT_EQ(second_output.consumed, second.size());

  // 渡したバイト列を書き換えても、取り出した値は変わらない
  input.assign(input.size(), 'x');
  ASSERT_TRUE(std::holds_alternative<Request>(first_output.result));
  ASSERT_TRUE(std::holds_alternative<Request>(second_output.result));
  EXPECT_EQ(
    describe(std::get<Request>(first_output.result)),
    "POST|/1||keep|Host=a|Content-Length=2|ab"
  );
  EXPECT_EQ(
    describe(std::get<Request>(second_output.result)), "GET|/2||keep|Host=b|"
  );
}

TEST(RequestParserTest, TellsWhetherRequestIsInProgress) {
  Receiver receiver;
  EXPECT_FALSE(receiver.in_progress());
  receiver.receive("");
  EXPECT_FALSE(receiver.in_progress());
  // 空行の途中、空行だけ、リクエスト行の途中、ヘッダー、本文の途中
  for (const std::string bytes :
       {"\r", "\n", "POST /", " HTTP/1.1\r\n", "Host: a\r\nContent-",
        "Length: 2\r\n\r\n", "a"}) {
    SCOPED_TRACE(testing::PrintToString(bytes));
    receiver.receive(bytes);
    EXPECT_TRUE(receiver.in_progress());
    receiver.receive("");
    EXPECT_TRUE(receiver.in_progress());
  }
  receiver.receive("b");
  EXPECT_FALSE(receiver.in_progress());
  EXPECT_EQ(receiver.results().size(), 1U);
}

#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
// 確保したまま解放していないメモリーの合計で、貯め続けないことを確かめる。
// サニタイザーのないビルドでは測れない。
constexpr std::size_t kMemoryTolerance = 1024;

TEST(RequestParserMemoryTest, HoldsNothingAfterError) {
  const std::string bytes(kMaxHeadSize, 'x');
  const std::size_t before = __sanitizer_get_current_allocated_bytes();
  RequestParser parser;
  // 読みかけの行と、読み終えたヘッダーを持たせてから、エラーにする
  static_cast<void>(parser.parse("GET / HTTP/1.1\r\nX: "));
  static_cast<void>(parser.parse(std::string_view(bytes).substr(0, 8000)));
  static_cast<void>(parser.parse("\r\nY: "));
  static_cast<void>(parser.parse(std::string_view(bytes).substr(0, 8000)));
  EXPECT_GT(__sanitizer_get_current_allocated_bytes(), before + 16000);
  static_cast<void>(parser.parse("\n"));
  for (int i = 0; i < 100; ++i) {
    const ParseOutput output = parser.parse(bytes);
    EXPECT_EQ(output.consumed, bytes.size());
    EXPECT_TRUE(std::holds_alternative<ParseError>(output.result));
  }
  EXPECT_LT(
    __sanitizer_get_current_allocated_bytes(), before + kMemoryTolerance
  );
}

TEST(RequestParserMemoryTest, HoldsNothingAfterClose) {
  const std::string bytes(kMaxHeadSize, 'x');
  const std::string closing = with_headers("Connection: close\r\n");
  const std::size_t before = __sanitizer_get_current_allocated_bytes();
  RequestParser parser;
  static_cast<void>(parser.parse(closing));
  for (int i = 0; i < 100; ++i) {
    const ParseOutput output = parser.parse(bytes);
    EXPECT_EQ(output.consumed, bytes.size());
    EXPECT_TRUE(std::holds_alternative<NeedMore>(output.result));
  }
  EXPECT_LT(
    __sanitizer_get_current_allocated_bytes(), before + kMemoryTolerance
  );
}

TEST(RequestParserMemoryTest, DoesNotGrowWithKeepAlive) {
  const std::string input =
    with_headers("Content-Length: 5000\r\n") + std::string(5000, 'x');
  RequestParser parser;
  const auto parse_split = [&] {
    static_cast<void>(parser.parse(std::string_view(input).substr(0, 30)));
    static_cast<void>(parser.parse(std::string_view(input).substr(30, 1000)));
    const ParseOutput output =
      parser.parse(std::string_view(input).substr(1030));
    EXPECT_TRUE(std::holds_alternative<Request>(output.result));
  };
  parse_split();
  const std::size_t before = __sanitizer_get_current_allocated_bytes();
  for (int i = 0; i < 1000; ++i) {
    parse_split();
  }
  EXPECT_LT(
    __sanitizer_get_current_allocated_bytes(), before + kMemoryTolerance
  );
}
#endif

TEST(RequestParserTest, SkipsOnlyOneEmptyLineBeforeEachRequest) {
  const std::string request = with_target("/");
  ASSERT_EQ(parse("\r\n" + request + "\r\n" + request).size(), 2U);
  EXPECT_EQ(
    parse("\r\n" + request + "\r\n" + request)[1], "GET|/||keep|Host=a|"
  );
  expect_bad_request("\r\n\r\n" + request);
  expect_bad_request("\n" + request);
}

TEST(RequestParserTest, AcceptsTargetForms) {
  const std::vector<std::pair<std::string, std::string>> cases = {
    {"http://example.com/a?b=1", "/a|b=1"},
    {"HTTP://example.com:80/a", "/a|"},
    {"http://example.com", "/|"},
    {"http://example.com?b=/1", "/|b=/1"},
    {"http://[::1]:80/a", "/a|"},
    {"/?", "/|"},
    {"/http://a", "/http://a|"},
  };
  for (const auto& [target, expected] : cases) {
    SCOPED_TRACE(target);
    const Request request = parse_one(with_target(target));
    EXPECT_EQ(request.path + "|" + request.query, expected);
  }
  EXPECT_EQ(parse_one("OPTIONS * HTTP/1.1\r\nHost: a\r\n\r\n").path, "*");
}

TEST(RequestParserTest, RejectsInvalidTarget) {
  for (const std::string target :
       {"", "a", "*", "?a", "/a#b", "/a b", "/a\tb", "/\x7f", "/\xe3\x81\x82",
        "http://", "http:///a", "http://:80/a", "http://u@a/", "http://a:x/",
        "https://a/", "http://[::1/", "a:80"}) {
    expect_bad_request(with_target(target));
  }
  expect_bad_request(with_target(std::string("/a\0b", 4)));
}

TEST(RequestParserTest, RejectsInvalidRequestLine) {
  for (const std::string line :
       {"GET", "GET /", "GET / ", " GET / HTTP/1.1", "GET  / HTTP/1.1",
        "GET /  HTTP/1.1", "GET / HTTP/1.1 ", "G(T / HTTP/1.1",
        "GET / http/1.1", "GET / HTTP/1", "GET / HTTP/1.10", "GET / HTTP/11.1",
        "GET / HTTP/1.x", "GET /\rHTTP/1.1"}) {
    expect_bad_request(line + "\r\nHost: a\r\n\r\n");
  }
}

TEST(RequestParserTest, RejectsOtherVersions) {
  for (const std::string version : {"1.0", "0.9", "1.2", "2.0"}) {
    // Host がなくても、バージョンのエラーを先に返す
    expect_error(
      "GET / HTTP/" + version + "\r\n\r\n", 505, "http_version_not_supported"
    );
  }
}

TEST(RequestParserTest, RejectsInvalidHeaderLine) {
  for (const std::string line :
       {"X : a", "X\t: a", ": a", "X", " X: a", "X: a\r\n b", "X: a\r\n\tb",
        "X(: a", "X: a\rb", "X: a\x01", "X: a\x7f", "X: a\nY: b"}) {
    expect_bad_request(with_headers(line + "\r\n"));
  }
  expect_bad_request(with_headers(std::string("X: a\0b\r\n", 8)));
  expect_bad_request(with_headers(std::string("X\0: a\r\n", 7)));
  // リクエスト行の直後の空白と、LF だけの改行
  expect_bad_request("GET / HTTP/1.1\r\n Host: a\r\n\r\n");
  expect_bad_request("GET / HTTP/1.1\nHost: a\n\n");
  expect_bad_request("GET / HTTP/1.1\r\nHost: a\r\n\n");
}

TEST(RequestParserTest, AcceptsTabAndNonAsciiInHeaderValue) {
  const Request request = parse_one(with_headers("X: a\tb\xe3\x81\x82\r\n"));
  ASSERT_NE(request.find_header("X"), nullptr);
  EXPECT_EQ(*request.find_header("X"), "a\tb\xe3\x81\x82");
}

TEST(RequestParserTest, RequiresExactlyOneValidHost) {
  const std::string line = "GET / HTTP/1.1\r\n";
  expect_bad_request(line + "\r\n");
  expect_bad_request(line + "Host: a\r\nhost: a\r\n\r\n");
  // 絶対形式でも Host は要る
  expect_bad_request("GET http://a/ HTTP/1.1\r\n\r\n");
  for (const std::string host :
       {"a b", "a/b", "u@a", "a:b", "a:1:2", "[::1", "[]", "[::1]x"}) {
    expect_bad_request(std::format("{}Host: {}\r\n\r\n", line, host));
  }
  for (const std::string host :
       {"", "a", "a:80", "127.0.0.1:18080", "[::1]", "[::1]:80"}) {
    SCOPED_TRACE(host);
    EXPECT_EQ(
      parse_one(std::format("{}HOST: {}\r\n\r\n", line, host)).method, "GET"
    );
  }
}

TEST(RequestParserTest, RejectsInvalidContentLength) {
  for (const std::string value :
       {"", "+1", "-1", "1a", "a", "0x1", "1 1", "1,1", "1, 1", "1.0",
        "18446744073709551616", "99999999999999999999999"}) {
    expect_bad_request(with_headers("Content-Length: " + value + "\r\n"));
  }
  expect_bad_request(
    with_headers("Content-Length: 1\r\ncontent-length: 2\r\n")
  );
  // 本文の上限より、値の食い違いを先に返す
  expect_bad_request(
    with_headers("Content-Length: 9999999\r\nContent-Length: 1\r\n")
  );
}

TEST(RequestParserTest, AcceptsEquivalentContentLength) {
  for (const std::string headers :
       {"Content-Length: 1\r\nContent-Length: 1\r\n",
        "Content-Length:  \t1 \r\n", "CONTENT-LENGTH: 001\r\n"}) {
    SCOPED_TRACE(headers);
    EXPECT_EQ(parse_one(with_headers(headers) + "x").body, "x");
  }
}

TEST(RequestParserTest, RejectsTransferEncoding) {
  for (const std::string value :
       {"chunked", "Chunked", "gzip, chunked", "chunked,"}) {
    expect_error(
      with_headers("Transfer-Encoding: " + value + "\r\n"), 411,
      "length_required"
    );
  }
  expect_error(
    with_headers("Transfer-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n"),
    411, "length_required"
  );

  for (const std::string value :
       {"", "gzip", "chunked, gzip", "chunked, chunked", "xchunked",
        "identity"}) {
    expect_bad_request(with_headers("Transfer-Encoding: " + value + "\r\n"));
  }
  expect_bad_request(
    with_headers("Transfer-Encoding: chunked\r\nContent-Length: 1\r\n")
  );
  expect_bad_request(
    with_headers("Content-Length: 0\r\nTransfer-Encoding: chunked\r\n")
  );
}

TEST(RequestParserTest, LimitsBodySize) {
  const std::string body(kMaxBodySize, 'x');
  const std::string head =
    with_headers("Content-Length: " + std::to_string(kMaxBodySize) + "\r\n");
  EXPECT_EQ(parse_one(head + body).body, body);

  // 本文が届く前に断る
  expect_error(
    with_headers(
      "Content-Length: " + std::to_string(kMaxBodySize + 1) + "\r\n"
    ),
    413, "body_too_large"
  );
  expect_error(
    with_headers("Content-Length: 18446744073709551615\r\n"), 413,
    "body_too_large"
  );
}

TEST(RequestParserTest, ReadsLargestBodyByteByByte) {
  const std::string input =
    with_headers("Content-Length: " + std::to_string(kMaxBodySize) + "\r\n") +
    std::string(kMaxBodySize, 'x');
  const std::vector<std::string> results = parse_by_byte(input);
  ASSERT_EQ(results.size(), 1U);
  EXPECT_TRUE(results[0].ends_with("|" + std::string(kMaxBodySize, 'x')));
}

TEST(RequestParserTest, LimitsHeadSizeByRequestLine) {
  const std::string largest = with_long_target(kMaxHeadSize);
  ASSERT_EQ(largest.size(), kMaxHeadSize);
  EXPECT_EQ(parse(largest).size(), 1U);
  EXPECT_EQ(parse(largest), parse_by_byte(largest));
  EXPECT_EQ(parse_one(largest).method, "GET");

  expect_error(with_long_target(kMaxHeadSize + 1), 414, "uri_too_long");
  // 改行がまだ届いていなくても断る
  expect_error("GET /" + std::string(kMaxHeadSize, 'x'), 414, "uri_too_long");
}

TEST(RequestParserTest, LimitsHeadSizeByHeaders) {
  const std::string largest = with_long_header(kMaxHeadSize);
  ASSERT_EQ(largest.size(), kMaxHeadSize);
  EXPECT_EQ(parse(largest), parse_by_byte(largest));
  EXPECT_EQ(parse_one(largest).method, "POST");
  // 読み飛ばす空行は数えない
  EXPECT_EQ(parse_one("\r\n" + largest).method, "POST");

  expect_error(with_long_header(kMaxHeadSize + 1), 431, "headers_too_large");
  std::string many = "GET / HTTP/1.1\r\nHost: a\r\n";
  while (many.size() <= kMaxHeadSize) {
    many += "X: a\r\n";
  }
  expect_error(many, 431, "headers_too_large");
}

TEST(RequestParserTest, BlamesLongerPartWhenHeadIsTooLarge) {
  const auto input_with_line_size = [](std::size_t size) {
    const std::string start = "GET /";
    const std::string end = " HTTP/1.1\r\n";
    return start + std::string(size - start.size() - end.size(), 'x') + end +
           "X: " + std::string(kMaxHeadSize, 'x');
  };
  expect_error(
    input_with_line_size(kMaxHeadSize / 2), 431, "headers_too_large"
  );
  expect_error(input_with_line_size(kMaxHeadSize / 2 + 1), 414, "uri_too_long");
}

TEST(RequestParserTest, ReturnsErrorFoundFirst) {
  const std::string filler(kMaxHeadSize, 'x');
  // 上限を超える前の行の誤りを、先に返す
  expect_bad_request("GET / HTTP/1.1\r\nX : a\r\nY: " + filler);
  expect_error(
    "GET / HTTP/1.0\r\nY: " + filler, 505, "http_version_not_supported"
  );
  // Host の欠けを、本文の長さより先に返す
  expect_bad_request("POST / HTTP/1.1\r\nContent-Length: 9999999\r\n\r\n");
  expect_bad_request("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n");
}

TEST(RequestParserTest, HeadSizeIsCountedPerRequest) {
  const std::string largest = with_long_header(kMaxHeadSize);
  ASSERT_EQ(parse(largest + largest).size(), 2U);
  EXPECT_EQ(parse(largest + largest)[1], parse(largest)[0]);
}

TEST(RequestParserTest, DetectsConnectionClose) {
  for (const std::string value :
       {"close", "Close", "keep-alive, close", "close ,x", ",close"}) {
    SCOPED_TRACE(value);
    EXPECT_FALSE(
      parse_one(with_headers("Connection: " + value + "\r\n")).keep_alive
    );
  }
  EXPECT_FALSE(
    parse_one(with_headers("Connection: close\r\nConnection: keep-alive\r\n"))
      .keep_alive
  );
  for (const std::string value : {"", "keep-alive", "closed", "x close"}) {
    SCOPED_TRACE(value);
    EXPECT_TRUE(
      parse_one(with_headers("Connection: " + value + "\r\n")).keep_alive
    );
  }
}

TEST(RequestParserTest, IgnoresInputAfterClose) {
  const std::string closing = with_headers("Connection: close\r\n");
  const std::string later = with_target("/later");
  RequestParser parser;
  const ParseOutput output = parser.parse(closing + later);
  EXPECT_TRUE(std::holds_alternative<Request>(output.result));
  EXPECT_EQ(output.consumed, closing.size());
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    const ParseOutput ignored = parser.parse(later);
    EXPECT_TRUE(std::holds_alternative<NeedMore>(ignored.result));
    EXPECT_EQ(ignored.consumed, later.size());
    EXPECT_FALSE(parser.in_progress());
  }
}

TEST(RequestParserTest, IgnoresInputAfterError) {
  const std::string input =
    with_headers("Transfer-Encoding: chunked\r\n") + with_target("/later");
  RequestParser parser;
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    const ParseOutput output = parser.parse(input);
    ASSERT_TRUE(std::holds_alternative<ParseError>(output.result));
    EXPECT_EQ(std::get<ParseError>(output.result).status, 411);
    EXPECT_EQ(output.consumed, input.size());
    EXPECT_FALSE(parser.in_progress());
  }
}

TEST(RequestParserTest, ReportsExpectContinueBeforeBody) {
  const std::string head =
    with_headers("Expect: 100-Continue\r\nContent-Length: 2\r\n");
  for (const std::string body : {"", "ab"}) {
    SCOPED_TRACE(body);
    RequestParser parser;
    const ParseOutput expect = parser.parse(head + body);
    EXPECT_EQ(expect.consumed, head.size());
    ASSERT_TRUE(std::holds_alternative<ExpectContinue>(expect.result));
    const Request& request = std::get<ExpectContinue>(expect.result).head;
    EXPECT_EQ(request.method, "POST");
    EXPECT_EQ(request.path, "/");
    EXPECT_NE(request.find_header("Content-Length"), nullptr);

    const ParseOutput empty = parser.parse("");
    EXPECT_EQ(empty.consumed, 0U);
    EXPECT_TRUE(std::holds_alternative<NeedMore>(empty.result));
    EXPECT_TRUE(parser.in_progress());

    const ParseOutput last = parser.parse("abc");
    EXPECT_EQ(last.consumed, 2U);
    ASSERT_TRUE(std::holds_alternative<Request>(last.result));
    EXPECT_EQ(std::get<Request>(last.result).body, "ab");
  }
}

TEST(RequestParserTest, IgnoresExpectWithoutBodyOrWithUnknownValue) {
  for (const std::string headers :
       {"Expect: 100-continue\r\n",
        "Expect: 100-continue\r\nContent-Length: 0\r\n",
        "Expect: other\r\nContent-Length: 1\r\n"}) {
    SCOPED_TRACE(headers);
    EXPECT_EQ(parse_one(with_headers(headers) + "x").method, "POST");
  }
}

TEST(RequestParserTest, RejectsTooLargeBodyInsteadOfContinue) {
  // 上限の 1 MiB より 1 大きい。
  // 上限を上げたら失敗するように、kMaxBodySize から作らない
  const std::string too_large = "1048577";
  expect_error(
    with_headers(
      "Expect: 100-continue\r\nContent-Length: " + too_large + "\r\n"
    ),
    413, "body_too_large"
  );
}

}  // namespace
}  // namespace ghost::http
