#include "ghost/http/request_parser.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <system_error>
#include <utility>

#include "syntax.hpp"

namespace ghost::http {
namespace {

// カンマ区切りの要素を順に渡す。空の要素は読み飛ばす。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-5.6.1
template <typename Function>
void for_each_element(std::string_view list, Function function) {
  while (!list.empty()) {
    const auto comma = std::min(list.find(','), list.size());
    const auto element = trim_whitespace(list.substr(0, comma));
    if (!element.empty()) {
      function(element);
    }
    list.remove_prefix(std::min(comma + 1, list.size()));
  }
}

// HTTP-version は DIGIT "." DIGIT で、大文字だけ。
// DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-2.3
bool is_http_version(std::string_view text) {
  return text.size() == 8 && text.starts_with("HTTP/") && is_digit(text[5]) &&
         text[6] == '.' && is_digit(text[7]);
}

// 空白、制御文字、ASCII の外、フラグメントを断る。
bool is_target(std::string_view text) {
  return !text.empty() && std::ranges::all_of(text, [](char c) {
    return c > 0x20 && c < 0x7f && c != '#';
  });
}

bool is_host_char(char c) {
  constexpr std::string_view kSymbols = "-._~!$&'()*+,;=%";
  return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         kSymbols.find(c) != std::string_view::npos;
}

// uri-host [ ":" port ] の形か。ホスト名は空でもよい。
// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-7.2
bool is_host(std::string_view text) {
  std::string_view port;
  if (text.starts_with('[')) {
    const auto end = text.find(']');
    if (end == std::string_view::npos || end == 1) {
      return false;
    }
    const auto address = text.substr(1, end - 1);
    if (!std::ranges::all_of(
            address, [](char c) { return c == ':' || is_host_char(c); })) {
      return false;
    }
    port = text.substr(end + 1);
  } else {
    const auto colon = std::min(text.find(':'), text.size());
    if (!std::ranges::all_of(text.substr(0, colon), is_host_char)) {
      return false;
    }
    port = text.substr(colon);
  }
  return port.empty() ||
         (port.front() == ':' && std::ranges::all_of(port.substr(1), is_digit));
}

// 数字だけで、桁があふれない値だけを返す。
std::optional<std::uint64_t> parse_content_length(std::string_view text) {
  std::uint64_t value = 0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const auto [parsed_end, error] = std::from_chars(begin, end, value);
  if (error != std::errc{} || parsed_end != end) {
    return std::nullopt;
  }
  return value;
}

// ヘッダーとの合計が上限を超えたとき、これより長いリクエスト行を原因とみなす
constexpr std::size_t kLongRequestLineSize = kMaxHeadSize / 2;

}  // namespace

const std::string* Request::find_header(std::string_view name) const {
  const auto found =
      std::ranges::find_if(headers, [name](const Header& header) {
        return equals_ignore_case(header.name, name);
      });
  return found == headers.end() ? nullptr : &found->value;
}

ParseOutput RequestParser::parse(std::string_view bytes) {
  const auto size = bytes.size();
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

  const auto body = bytes.substr(0, content_length_ - request_.body.size());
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
    const auto remaining = kMaxHeadSize - head_size_ - partial_line_.size();
    const auto unread = bytes.substr(0, remaining);
    const auto newline = unread.find('\n');
    if (newline == std::string_view::npos) {
      if (unread.size() < remaining) {
        partial_line_.append(unread);
        bytes.remove_prefix(unread.size());
        return false;
      }
      // 上限までに空行がない
      if (state_ == State::kRequestLine ||
          request_line_size_ > kLongRequestLineSize) {
        fail(414, "uri_too_long");
      } else {
        fail(431, "headers_too_large");
      }
      return true;
    }

    auto line = unread.substr(0, newline + 1);
    bytes.remove_prefix(line.size());
    if (!partial_line_.empty()) {
      partial_line_.append(line);
      line = partial_line_;
    }
    head_size_ += line.size();
    // LF だけの改行は断る。前段と行の区切りが食い違うと、リクエストの区切りも
    // ずれる
    // DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-2.2
    if (!line.ends_with("\r\n")) {
      fail(400, "bad_request");
      return true;
    }
    line.remove_suffix(2);
    if (state_ == State::kHeaders) {
      if (line.empty()) {
        finish_head();
      } else {
        parse_header_line(line);
      }
    } else if (line.empty() && !skipped_empty_line_) {
      skipped_empty_line_ = true;
      head_size_ = 0;
    } else {
      request_line_size_ = head_size_;
      parse_request_line(line);
    }
    partial_line_.clear();
  }
  return true;
}

void RequestParser::parse_request_line(std::string_view line) {
  const auto method_end = line.find(' ');
  if (method_end == std::string_view::npos) {
    return fail(400, "bad_request");
  }
  const auto target_end = line.find(' ', method_end + 1);
  if (target_end == std::string_view::npos) {
    return fail(400, "bad_request");
  }
  const auto method = line.substr(0, method_end);
  auto target = line.substr(method_end + 1, target_end - method_end - 1);
  const auto version = line.substr(target_end + 1);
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
    const auto host_end = std::min(target.find_first_of("/?"), target.size());
    const auto host = target.substr(0, host_end);
    if (host.empty() || host.front() == ':' || !is_host(host)) {
      return fail(400, "bad_request");
    }
    target.remove_prefix(host_end);
  }

  const auto path_end = std::min(target.find('?'), target.size());
  const auto path = target.substr(0, path_end);
  if (is_absolute && path.empty()) {
    request_.path = "/";
  } else if (path.starts_with('/') || (method == "OPTIONS" && target == "*")) {
    request_.path = path;
  } else {
    return fail(400, "bad_request");
  }
  if (path_end < target.size()) {
    request_.query = target.substr(path_end + 1);
  }
  request_.method = method;
  state_ = State::kHeaders;
}

void RequestParser::parse_header_line(std::string_view line) {
  // 折り返しと、コロンの前の空白は、名前が token にならないので断られる
  const auto colon = line.find(':');
  if (colon == std::string_view::npos || !is_token(line.substr(0, colon))) {
    return fail(400, "bad_request");
  }
  const auto value = trim_whitespace(line.substr(colon + 1));
  if (!is_field_value(value)) {
    return fail(400, "bad_request");
  }
  request_.headers.push_back(
      {std::string(line.substr(0, colon)), std::string(value)});
}

void RequestParser::finish_head() {
  bool has_host = false;
  bool has_transfer_encoding = false;
  int chunked_count = 0;
  bool ends_with_chunked = false;
  bool wants_continue = false;
  std::optional<std::uint64_t> content_length;

  for (const auto& [name, value] : request_.headers) {
    if (equals_ignore_case(name, "Host")) {
      if (has_host || !is_host(value)) {
        return fail(400, "bad_request");
      }
      has_host = true;
    } else if (equals_ignore_case(name, "Content-Length")) {
      const auto length = parse_content_length(value);
      if (!length || (content_length && *content_length != *length)) {
        return fail(400, "bad_request");
      }
      content_length = length;
    } else if (equals_ignore_case(name, "Transfer-Encoding")) {
      has_transfer_encoding = true;
      for_each_element(value, [&](std::string_view coding) {
        ends_with_chunked = equals_ignore_case(coding, "chunked");
        chunked_count += ends_with_chunked ? 1 : 0;
      });
    } else if (equals_ignore_case(name, "Connection")) {
      for_each_element(value, [&](std::string_view option) {
        if (equals_ignore_case(option, "close")) {
          request_.keep_alive = false;
        }
      });
    } else if (equals_ignore_case(name, "Expect")) {
      // ほかの期待は無視する。417 を返すかは任意と決められている
      // DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-10.1.1
      for_each_element(value, [&](std::string_view expectation) {
        if (equals_ignore_case(expectation, "100-continue")) {
          wants_continue = true;
        }
      });
    }
  }

  if (!has_host || (has_transfer_encoding && content_length)) {
    return fail(400, "bad_request");
  }
  if (has_transfer_encoding) {
    // chunked は最後に 1 回だけ付けられる
    // DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-6.1
    if (!ends_with_chunked || chunked_count != 1) {
      return fail(400, "bad_request");
    }
    return fail(411, "length_required");
  }
  const auto length = content_length.value_or(0);
  if (length > kMaxBodySize) {
    return fail(413, "body_too_large");
  }
  content_length_ = static_cast<std::size_t>(length);
  expects_continue_ = wants_continue && content_length_ > 0;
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
