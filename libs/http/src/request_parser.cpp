#include "ghost/http/request_parser.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

#include "syntax.hpp"

namespace ghost::http {
namespace {

// ヘッダーとの合計が上限を超えたとき、これより長いリクエスト行を原因とみなす
constexpr std::size_t kLongRequestLineSize = kMaxHeadSize / 2;

// 本文の区切りと接続の扱いを決めるヘッダーから、読み取った値。
struct FramingHeaders {
  bool has_host = false;
  std::optional<std::uint64_t> content_length;
  bool has_transfer_encoding = false;
  int chunked_count = 0;
  bool ends_with_chunked = false;
  bool wants_close = false;
  bool wants_continue = false;
};

bool read_host(std::string_view value, FramingHeaders& framing) {
  if (framing.has_host || !is_host(value)) {
    return false;
  }
  framing.has_host = true;
  return true;
}

// 同じ値の重複は受ける。
bool read_content_length(std::string_view value, FramingHeaders& framing) {
  const std::optional<std::uint64_t> length =
    parse_digits<std::uint64_t>(value);
  if (!length ||
      (framing.content_length && *framing.content_length != *length)) {
    return false;
  }
  framing.content_length = length;
  return true;
}

void read_transfer_encoding(std::string_view value, FramingHeaders& framing) {
  framing.has_transfer_encoding = true;
  for_each_element(value, [&framing](std::string_view coding) {
    framing.ends_with_chunked = equals_ignore_case(coding, "chunked");
    framing.chunked_count += framing.ends_with_chunked ? 1 : 0;
  });
}

// ヘッダー 1 つを読み、framing に足す。ほかのヘッダーは読み飛ばす。
// 値の形が正しくないときと、重複を受けないときは、false を返す。
bool read_framing_header(const Header& header, FramingHeaders& framing) {
  const auto& [name, value] = header;
  if (equals_ignore_case(name, "Host")) {
    return read_host(value, framing);
  }
  if (equals_ignore_case(name, "Content-Length")) {
    return read_content_length(value, framing);
  }
  if (equals_ignore_case(name, "Transfer-Encoding")) {
    read_transfer_encoding(value, framing);
    return true;
  }
  if (equals_ignore_case(name, "Connection")) {
    for_each_element(value, [&framing](std::string_view option) {
      if (equals_ignore_case(option, "close")) {
        framing.wants_close = true;
      }
    });
    return true;
  }
  if (equals_ignore_case(name, "Expect")) {
    // ほかの期待は無視する。417 を返すかは任意と決められている
    // DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-10.1.1
    for_each_element(value, [&framing](std::string_view expectation) {
      if (equals_ignore_case(expectation, "100-continue")) {
        framing.wants_continue = true;
      }
    });
  }
  return true;
}

// すべてのヘッダーを読んだあとに、リクエストを断る理由を返す。
// 断らないなら nullopt を返す。
std::optional<ParseError> find_framing_error(const FramingHeaders& framing) {
  if (!framing.has_host ||
      (framing.has_transfer_encoding && framing.content_length)) {
    return ParseError{400, "bad_request"};
  }
  if (framing.has_transfer_encoding) {
    // chunked は最後に 1 回だけ付けられる
    // DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-6.1
    if (!framing.ends_with_chunked || framing.chunked_count != 1) {
      return ParseError{400, "bad_request"};
    }
    return ParseError{411, "length_required"};
  }
  if (framing.content_length.value_or(0) > kMaxBodySize) {
    return ParseError{413, "body_too_large"};
  }
  return std::nullopt;
}

}  // namespace

const std::string* Request::find_header(std::string_view name) const {
  const std::vector<Header>::const_iterator found =
    std::ranges::find_if(headers, [name](const Header& header) {
      return equals_ignore_case(header.name, name);
    });
  return found == headers.end() ? nullptr : &found->value;
}

ParseOutput RequestParser::parse(std::string_view bytes) {
  const std::size_t size = bytes.size();
  if ((state_ == State::kRequestLine || state_ == State::kHeaders) &&
      !read_head(bytes)) {
    return {size, NeedMore{}};
  }
  if (error_) {
    return {size, *error_};
  }
  if (state_ == State::kClosed) {
    return {size, NeedMore{}};
  }
  // 本文がもう届いていても返す。届き方によって結果を変えないため
  if (expects_continue_) {
    expects_continue_ = false;
    return {size - bytes.size(), ExpectContinue{request_}};
  }

  const std::string_view body =
    bytes.substr(0, content_length_ - request_.body.size());
  request_.body.append(body);
  bytes.remove_prefix(body.size());
  if (request_.body.size() < content_length_) {
    return {size, NeedMore{}};
  }

  Request request = std::exchange(request_, Request{});
  head_size_ = 0;
  request_line_size_ = 0;
  skipped_empty_line_ = false;
  content_length_ = 0;
  state_ = request.keep_alive ? State::kRequestLine : State::kClosed;
  return {size - bytes.size(), std::move(request)};
}

bool RequestParser::in_progress() const {
  return state_ == State::kHeaders || state_ == State::kBody ||
         (state_ == State::kRequestLine &&
          (skipped_empty_line_ || !partial_line_.empty()));
}

bool RequestParser::read_head(std::string_view& bytes) {
  while (state_ == State::kRequestLine || state_ == State::kHeaders) {
    const std::size_t remaining =
      kMaxHeadSize - head_size_ - partial_line_.size();
    const std::string_view unread = bytes.substr(0, remaining);
    const std::size_t newline = unread.find('\n');
    if (newline == std::string_view::npos) {
      if (unread.size() < remaining) {
        partial_line_.append(unread);
        bytes.remove_prefix(unread.size());
        return false;
      }
      fail_too_large_head();
      return true;
    }

    std::string_view line = unread.substr(0, newline + 1);
    bytes.remove_prefix(line.size());
    if (!partial_line_.empty()) {
      partial_line_.append(line);
      line = partial_line_;
    }
    head_size_ += line.size();
    parse_line(line);
    partial_line_.clear();
  }
  return true;
}

void RequestParser::fail_too_large_head() {
  if (state_ == State::kRequestLine ||
      request_line_size_ > kLongRequestLineSize) {
    return fail(414, "uri_too_long");
  }
  fail(431, "headers_too_large");
}

void RequestParser::parse_line(std::string_view line) {
  // LF だけの改行は断る。
  // 前段と行の区切りが食い違うと、リクエストの区切りもずれる。
  // DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-2.2
  if (!line.ends_with("\r\n")) {
    return fail(400, "bad_request");
  }
  line.remove_suffix(2);
  if (state_ == State::kHeaders && line.empty()) {
    return finish_head();
  }
  if (state_ == State::kHeaders) {
    return parse_header_line(line);
  }
  if (line.empty() && !skipped_empty_line_) {
    skipped_empty_line_ = true;
    head_size_ = 0;
    return;
  }
  request_line_size_ = head_size_;
  parse_request_line(line);
}

void RequestParser::parse_request_line(std::string_view line) {
  const std::size_t method_end = line.find(' ');
  if (method_end == std::string_view::npos) {
    return fail(400, "bad_request");
  }
  const std::size_t target_end = line.find(' ', method_end + 1);
  if (target_end == std::string_view::npos) {
    return fail(400, "bad_request");
  }
  const std::string_view method = line.substr(0, method_end);
  std::string_view target =
    line.substr(method_end + 1, target_end - method_end - 1);
  const std::string_view version = line.substr(target_end + 1);
  if (!is_token(method) || !is_target(target) || !is_http_version(version)) {
    return fail(400, "bad_request");
  }
  if (version != "HTTP/1.1") {
    return fail(505, "http_version_not_supported");
  }

  // 絶対形式では、ホストを確かめてから捨てる
  // DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-3.2.2
  constexpr std::string_view kScheme = "http://";
  const bool is_absolute =
    equals_ignore_case(target.substr(0, kScheme.size()), kScheme);
  if (is_absolute) {
    target.remove_prefix(kScheme.size());
    const std::size_t host_end =
      std::min(target.find_first_of("/?"), target.size());
    const std::string_view host = target.substr(0, host_end);
    if (host.empty() || host.front() == ':' || !is_host(host)) {
      return fail(400, "bad_request");
    }
    target.remove_prefix(host_end);
  }

  const std::size_t path_end = std::min(target.find('?'), target.size());
  std::string_view path = target.substr(0, path_end);
  if (is_absolute && path.empty()) {
    path = "/";
  }
  const bool is_asterisk = method == "OPTIONS" && target == "*";
  if (!path.starts_with('/') && !is_asterisk) {
    return fail(400, "bad_request");
  }
  request_.path = path;
  if (path_end < target.size()) {
    request_.query = target.substr(path_end + 1);
  }
  request_.method = method;
  state_ = State::kHeaders;
}

void RequestParser::parse_header_line(std::string_view line) {
  // 折り返しと、コロンの前の空白は、名前が token にならないので断られる
  const std::size_t colon = line.find(':');
  if (colon == std::string_view::npos || !is_token(line.substr(0, colon))) {
    return fail(400, "bad_request");
  }
  const std::string_view value = trim_whitespace(line.substr(colon + 1));
  if (!is_field_value(value)) {
    return fail(400, "bad_request");
  }
  request_.headers.push_back(
    {std::string(line.substr(0, colon)), std::string(value)}
  );
}

void RequestParser::finish_head() {
  FramingHeaders framing;
  for (const Header& header : request_.headers) {
    if (!read_framing_header(header, framing)) {
      return fail(400, "bad_request");
    }
  }
  if (const std::optional<ParseError> error = find_framing_error(framing)) {
    return fail(error->status, error->code);
  }
  request_.keep_alive = !framing.wants_close;
  content_length_ =
    static_cast<std::size_t>(framing.content_length.value_or(0));
  expects_continue_ = framing.wants_continue && content_length_ > 0;
  state_ = State::kBody;
}

// partial_line_ を捨てるので、呼んだあとは、行を指す string_view を使わない。
void RequestParser::fail(int status, std::string_view code) {
  // 先に作る。ここで例外が出ても、error_ のないまま kFailed にならない
  error_ = ParseError{status, std::string(code)};
  state_ = State::kFailed;
  // 空の文字列を代入しても容量が残るので、中身を取り出して壊す
  std::string().swap(partial_line_);
  static_cast<void>(std::exchange(request_, Request{}));
}

}  // namespace ghost::http
