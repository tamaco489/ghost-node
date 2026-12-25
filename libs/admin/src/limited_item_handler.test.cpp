#include "ghost/admin/limited_item_handler.hpp"

#include <gtest/gtest.h>

#include <string>
#include <variant>

#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

server::Step first_step(const std::string& id, const std::string& body) {
  return change_limited_item(make_exchange(body, {{"limited_item_id", id}}));
}

// DB を使わずに 400 を返すかを確かめ、エラーの文章を返す。
std::string rejected_message(const std::string& id, const std::string& body) {
  const server::Step step = first_step(id, body);
  const auto* response = std::get_if<http::Response>(&step.action);
  if (response == nullptr) {
    ADD_FAILURE() << "応答ではなく、待ちを返した";
    return "";
  }
  EXPECT_EQ(response->status, 400);
  EXPECT_EQ(error_code(*response), "invalid_parameter");
  return error_message(*response);
}

TEST(LimitedItemHandler, RejectsInvalidId) {
  for (const std::string id : {"0", "-1", "01", "a", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    EXPECT_EQ(rejected_message(id, "{}"),
              "limited_item_id must be an integer greater than or equal to 1");
  }
}

TEST(LimitedItemHandler, RejectsInvalidBody) {
  for (const std::string body :
       {"", "[]", R"({"stock_total":-1})", R"({"stock_total":1000000001})",
        R"({"stock_total":1.0})", R"({"stock_total":null})",
        R"({"price_paid_gems":-1})", R"({"price_paid_gems":1000000000000001})",
        R"({"sale_starts_at":null})", R"({"sale_starts_at":0})",
        R"({"sale_starts_at":"2026-01-01"})",
        R"({"sale_starts_at":"1969-12-31T23:59:59.999Z"})",
        R"({"sale_ends_at":"2026-01-01T00:00:00"})",
        R"({"sale_ends_at":"9000-01-01T00:00:00Z"})", R"({"clear_records":1})",
        R"({"clear_records":null})", R"({"reserved_count":0})",
        R"({"stock_total":1,"stock_total":1})"}) {
    SCOPED_TRACE(body);
    EXPECT_NE(rejected_message("1", body), "");
  }
  EXPECT_EQ(rejected_message("1", R"({"sale_ends_at":"x"})"),
            "sale_ends_at must be an existing RFC 3339 date-time with a time "
            "offset, such as 2026-12-24T12:00:00+09:00");
  EXPECT_EQ(
      rejected_message("1", R"({"sale_starts_at":"9000-01-01T00:00:00Z"})"),
      "sale_starts_at must be from 1970-01-01T00:00:00.000Z to "
      "8999-12-31T23:59:59.999Z");
}

TEST(LimitedItemHandler, AcceptsBothEndsOfRange) {
  for (const std::string body :
       {"{}",
        R"({"stock_total":0,"price_paid_gems":0,)"
        R"("sale_starts_at":"1970-01-01T00:00:00Z","clear_records":false})",
        R"({"stock_total":1000000000,"price_paid_gems":1000000000000000,)"
        R"("sale_ends_at":"8999-12-31T23:59:59.999Z","clear_records":true})"}) {
    SCOPED_TRACE(body);
    const server::Step step = first_step("9223372036854775807", body);
    EXPECT_TRUE(std::holds_alternative<server::Offload>(step.action));
  }
}

}  // namespace
}  // namespace ghost::admin
