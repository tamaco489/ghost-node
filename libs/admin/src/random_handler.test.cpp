#include "ghost/admin/random_handler.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "test_request.hpp"

namespace ghost::admin {
namespace {

std::vector<std::int64_t> draw(sim::Random& random) {
  std::vector<std::int64_t> values(5);
  for (auto& value : values) {
    value = random.uniform("a", 0, 1'000'000);
  }
  return values;
}

TEST(RandomHandler, RestartsFromGivenSeed) {
  sim::Random random;
  const auto handler = random_handler(random);
  for (const std::uint64_t seed : {std::uint64_t{0}, std::uint64_t{7},
                                   std::uint64_t{9'007'199'254'740'991}}) {
    SCOPED_TRACE(seed);
    sim::Random expected(seed);
    const auto values = draw(expected);
    // 2 回目も、列の途中からではなく、初めからになる
    for (int i = 0; i < 2; ++i) {
      const http::Response response =
          send_body(handler, R"({"seed":)" + std::to_string(seed) + "}");
      EXPECT_EQ(response.status, 204);
      EXPECT_EQ(response.body, "");
      EXPECT_EQ(draw(random), values);
    }
  }
}

TEST(RandomHandler, RejectsInvalidBodyWithoutChange) {
  sim::Random random(1);
  sim::Random expected(1);
  const auto handler = random_handler(random);
  for (const std::string body :
       {"", "[]", "{}", R"({"seed":-1})", R"({"seed":9007199254740992})",
        R"({"seed":18446744073709551615})", R"({"seed":1.0})",
        R"({"seed":"1"})", R"({"seed":true})", R"({"seed":null})",
        R"({"seed":1,"seed":2})", R"({"seed":1,"x":2})"}) {
    SCOPED_TRACE(body);
    const http::Response response = send_body(handler, body);
    EXPECT_EQ(response.status, 400);
    EXPECT_EQ(error_code(response), "invalid_parameter");
    EXPECT_EQ(draw(random), draw(expected));
  }
}

}  // namespace
}  // namespace ghost::admin
