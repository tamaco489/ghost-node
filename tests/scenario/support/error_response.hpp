#pragma once

#include <gtest/gtest.h>

#include <string_view>

#include "support/http_client.hpp"

namespace ghost::scenario {

// status のステータスと、決めた形の本文を返したかを確かめる。
// 本文の形: {"error":{"code":"<code>","message":"<空でない文>"}}
//
// 使い方:
//   EXPECT_TRUE(is_error(response, 404, "route_not_found"));
[[nodiscard]] ::testing::AssertionResult is_error(const HttpResponse& response,
                                                  int status,
                                                  std::string_view code);

}  // namespace ghost::scenario
