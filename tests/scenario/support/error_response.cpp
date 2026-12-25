#include "support/error_response.hpp"

#include <nlohmann/json.hpp>
#include <string>

namespace ghost::scenario {
namespace {

// 決めた形なら code を、違えば空の文字列を返す。
std::string error_code(const HttpResponse& response) {
  const auto body = nlohmann::json::parse(response.body, nullptr, false);
  if (!body.is_object() || body.size() != 1 || !body.contains("error")) {
    return "";
  }
  const auto& error = body["error"];
  if (!error.is_object() || error.size() != 2 || !error.contains("code") ||
      !error["code"].is_string() || !error.contains("message") ||
      !error["message"].is_string() ||
      error["message"].get_ref<const std::string&>().empty()) {
    return "";
  }
  return error["code"].get<std::string>();
}

}  // namespace

::testing::AssertionResult is_error(const HttpResponse& response, int status,
                                    std::string_view code) {
  const auto content_type = response.header("Content-Type");
  const auto content_types = response.headers.count("Content-Type");
  if (response.status == status && content_types == 1 &&
      content_type == "application/json" && error_code(response) == code) {
    return ::testing::AssertionSuccess();
  }
  return ::testing::AssertionFailure()
         << "期待: " << status << " " << code << "\n応答: " << response.status
         << " " << content_type.value_or("(なし)") << " (Content-Type は "
         << content_types << " 個)\n"
         << response.body;
}

}  // namespace ghost::scenario
