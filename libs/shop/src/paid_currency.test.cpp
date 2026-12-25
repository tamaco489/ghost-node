#include "ghost/shop/paid_currency.hpp"

#include <gtest/gtest.h>

#include <string>
#include <variant>

namespace ghost::shop {
namespace {

http::Request make_request(const std::string& body) {
  http::Request request;
  request.headers = {{"idempotency-key", "key 1"}};
  request.body = body;
  return request;
}

// Error の status と code。読めていれば空。
std::string failure_of(const http::Request& request) {
  const auto result = parse_order(request);
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? ""
                          : std::to_string(error->status) + " " + error->code;
}

// キーの形式と商品の有無は、あとで確かめるので、そのまま受け取る
TEST(ParseOrder, ReadsKeyAndProduct) {
  const auto result =
      parse_order(make_request(R"({"product_id":"none","other":1})"));
  ASSERT_TRUE(std::holds_alternative<Order>(result));
  const auto& order = std::get<Order>(result);
  EXPECT_EQ(order.idempotency_key, "key 1");
  EXPECT_EQ(order.product_id, "none");
}

TEST(ParseOrder, RequiresKey) {
  http::Request request = make_request(R"({"product_id":"gems_120"})");
  request.headers.clear();
  EXPECT_EQ(failure_of(request), "400 invalid_parameter");
}

TEST(ParseOrder, RejectsInvalidBody) {
  for (const std::string body :
       {"", "[]", "{}", R"({"product_id":null})", R"({"product_id":120})",
        R"({"product_id":"gems_120")"}) {
    SCOPED_TRACE(body);
    EXPECT_EQ(failure_of(make_request(body)), "400 invalid_parameter");
  }
}

}  // namespace
}  // namespace ghost::shop
