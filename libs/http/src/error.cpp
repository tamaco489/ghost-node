#include "ghost/http/error.hpp"

#include <nlohmann/json.hpp>
#include <string_view>
#include <utility>

#include "ghost/http/json_response.hpp"

namespace ghost::http {
namespace {

std::string_view parse_error_message(int status) {
  switch (status) {
    case 411:
      return "Content-Length is required";
    case 413:
      return "request body is too large";
    case 414:
      return "request target is too long";
    case 431:
      return "request headers are too large";
    case 505:
      return "only HTTP/1.1 is supported";
    default:
      return "malformed request";
  }
}

// リクエストの区切りが分からない、または残りを読まないエラーか。
bool closes_connection(const Error& error) {
  switch (error.status) {
    case 411:
    case 413:
    case 414:
    case 431:
    case 505:
      return true;
    default:
      return error.code == "bad_request";
  }
}

}  // namespace

Error invalid_parameter(std::string message) {
  return {.status = 400,
          .code = "invalid_parameter",
          .message = std::move(message)};
}

Error internal_error() {
  return {.status = 500,
          .code = "internal_error",
          .message = "internal server error"};
}

Error to_error(const ParseError& error) {
  return {.status = error.status,
          .code = error.code,
          .message = std::string(parse_error_message(error.status))};
}

Response error_response(const Error& error) {
  nlohmann::json body;
  body["error"]["code"] = error.code;
  body["error"]["message"] = error.message;
  Response response = json_response(error.status, body);
  response.headers = error.headers;
  response.keep_alive = !closes_connection(error);
  return response;
}

}  // namespace ghost::http
