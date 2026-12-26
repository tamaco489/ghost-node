#include "ghost/http/response_writer.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <stdexcept>

#include "syntax.hpp"

namespace ghost::http {
namespace {

// 応答の組み立てで付けるので、呼ぶ側からは受け取らない。
// 二重に付くと、応答の区切りを読み違えられる
constexpr std::array<std::string_view, 5> kReservedHeaders = {
  "Date", "Content-Length", "Content-Type", "Connection", "Transfer-Encoding"
};

// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-15
std::string_view reason_phrase(int status) {
  switch (status) {
    case 200:
      return "OK";
    case 201:
      return "Created";
    case 202:
      return "Accepted";
    case 204:
      return "No Content";
    case 304:
      return "Not Modified";
    case 400:
      return "Bad Request";
    case 401:
      return "Unauthorized";
    case 403:
      return "Forbidden";
    case 404:
      return "Not Found";
    case 405:
      return "Method Not Allowed";
    case 408:
      return "Request Timeout";
    case 409:
      return "Conflict";
    case 411:
      return "Length Required";
    case 413:
      return "Content Too Large";
    case 414:
      return "URI Too Long";
    case 415:
      return "Unsupported Media Type";
    case 422:
      return "Unprocessable Content";
    case 429:
      return "Too Many Requests";
    case 431:
      return "Request Header Fields Too Large";
    case 500:
      return "Internal Server Error";
    case 501:
      return "Not Implemented";
    case 502:
      return "Bad Gateway";
    case 503:
      return "Service Unavailable";
    case 504:
      return "Gateway Timeout";
    case 505:
      return "HTTP Version Not Supported";
    default:
      // 理由の文は省略できる
      return "";
  }
}

// DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-5.6.7
std::string format_date(std::chrono::sys_seconds time) {
  constexpr std::array<std::string_view, 7> kDays = {"Sun", "Mon", "Tue", "Wed",
                                                     "Thu", "Fri", "Sat"};
  constexpr std::array<std::string_view, 12> kMonths = {"Jan", "Feb", "Mar",
                                                        "Apr", "May", "Jun",
                                                        "Jul", "Aug", "Sep",
                                                        "Oct", "Nov", "Dec"};
  const std::chrono::sys_days day = std::chrono::floor<std::chrono::days>(time);
  const std::chrono::year_month_day date{day};
  const std::chrono::weekday weekday{day};
  const std::chrono::hh_mm_ss clock{time - day};
  return std::format(
    "{}, {:02} {} {:04} {:02}:{:02}:{:02} GMT", kDays.at(weekday.c_encoding()),
    static_cast<unsigned>(date.day()),
    kMonths.at(static_cast<unsigned>(date.month()) - 1),
    static_cast<int>(date.year()), clock.hours().count(),
    clock.minutes().count(), clock.seconds().count()
  );
}

void append_header(
  std::string& output,
  std::string_view name,
  std::string_view value
) {
  // 改行が混ざると、別のヘッダーや応答を差し込まれる
  if (!is_token(name) || !is_field_value(value)) {
    throw std::invalid_argument("invalid response header");
  }
  output.append(name).append(": ").append(value).append("\r\n");
}

}  // namespace

std::string ResponseWriter::serialize(
  const Response& response,
  std::chrono::system_clock::time_point now
) {
  if (response.status < 200 || response.status > 599) {
    throw std::invalid_argument("invalid response status");
  }
  const std::chrono::sys_seconds second =
    std::chrono::floor<std::chrono::seconds>(now);
  if (date_second_ != second) {
    date_ = format_date(second);
    date_second_ = second;
  }

  // DOC: https://www.rfc-editor.org/rfc/rfc9112.html#section-6.3
  const bool has_body = response.status != 204 && response.status != 304;
  const bool sends_body = has_body && !response.omit_body;

  constexpr std::size_t kTypicalHeadSize = 256;
  std::string output;
  output.reserve(kTypicalHeadSize + (sends_body ? response.body.size() : 0));
  output.append("HTTP/1.1 ")
    .append(std::to_string(response.status))
    .append(" ")
    .append(reason_phrase(response.status))
    .append("\r\n");
  append_header(output, "Date", date_);
  if (has_body) {
    append_header(
      output, "Content-Length", std::to_string(response.body.size())
    );
    if (!response.content_type.empty()) {
      append_header(output, "Content-Type", response.content_type);
    }
  }
  if (!response.keep_alive) {
    append_header(output, "Connection", "close");
  }
  for (const auto& [name, value] : response.headers) {
    const bool is_reserved =
      std::ranges::any_of(kReservedHeaders, [&name](std::string_view reserved) {
        return equals_ignore_case(name, reserved);
      });
    if (is_reserved) {
      throw std::invalid_argument("reserved response header");
    }
    append_header(output, name, value);
  }
  output.append("\r\n");
  if (sends_body) {
    output.append(response.body);
  }
  return output;
}

}  // namespace ghost::http
