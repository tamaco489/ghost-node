#include "ghost/http/json_response.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <string>

namespace ghost::http {
namespace {

TEST(JsonResponseTest, SetsStatusContentTypeAndBody) {
  const auto response = json_response(201, {{"id", 1}, {"name", "a\"\n"}});
  EXPECT_EQ(response.status, 201);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(response.body, R"({"id":1,"name":"a\"\n"})");
  EXPECT_TRUE(response.headers.empty());
  EXPECT_TRUE(response.keep_alive);
}

TEST(JsonResponseTest, ReplacesInvalidUtf8InKeysAndValues) {
  const nlohmann::json body = {{"k\xff", "v\xc3"}, {"valid", "\xe3\x81\x82"}};
  std::string text;
  ASSERT_NO_THROW(text = json_response(200, body).body);
  EXPECT_EQ(nlohmann::json::parse(text),
            nlohmann::json({{"k\xef\xbf\xbd", "v\xef\xbf\xbd"},
                            {"valid", "\xe3\x81\x82"}}));
}

}  // namespace
}  // namespace ghost::http
