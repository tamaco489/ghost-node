#include "ghost/admin/latency_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <nlohmann/json.hpp>
#include <string>

#include "ghost/sim/random.hpp"
#include "test_request.hpp"

namespace ghost::admin {
namespace {

using std::chrono::milliseconds;

class LatencyHandler : public ::testing::Test {
 protected:
  http::Response send(const std::string& body) const {
    return send_body(handler_, body);
  }

  // 200 で state を返すかを確かめる
  void expect_state(const std::string& body,
                    const nlohmann::json& state) const {
    SCOPED_TRACE(body);
    const http::Response response = send(body);
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(nlohmann::json::parse(response.body), state);
  }

  // エラーを返し、設定が変わらないかを確かめる
  void expect_error(const std::string& body, int status,
                    const std::string& code) const {
    SCOPED_TRACE(body);
    const auto before = injection_.settings();
    const http::Response response = send(body);
    EXPECT_EQ(response.status, status);
    EXPECT_EQ(error_code(response), code);
    // 変えるたびに新しい塊になるので、同じ塊なら、何も変わっていない
    EXPECT_EQ(injection_.settings(), before);
  }

  sim::Random random_;
  sim::Injection injection_{
      random_,
      {{"GET /plain", {}},
       {"GET /locked", {.delay_limit = milliseconds{200}}},
       {"GET /list",
        {.defaults = {.delay_per_unit = milliseconds{5}},
         .unit_delay_limit = milliseconds{500}}}},
      {}};
  server::Handler handler_ = latency_handler(injection_);
};

TEST_F(LatencyHandler, ChangesSettingsAndReturnsThem) {
  expect_state(
      R"({"endpoint":"GET /plain","min_ms":1,"max_ms":60000,"reset_rate":0.25})",
      {{"endpoint", "GET /plain"},
       {"min_ms", 1},
       {"max_ms", 60000},
       {"per_unit_ms", nullptr},
       {"reset_rate", 0.25}});
  const auto settings = injection_.settings();
  const auto& plain = settings->endpoints.at("GET /plain");
  EXPECT_EQ(plain.min_delay, milliseconds{1});
  EXPECT_EQ(plain.max_delay, milliseconds{60000});
  EXPECT_EQ(plain.reset_rate, 0.25);
  // ほかのエンドポイントは変わらない
  EXPECT_EQ(settings->endpoints.at("GET /locked").max_delay, milliseconds{0});
}

TEST_F(LatencyHandler, KeepsOmittedOptionalFields) {
  expect_state(
      R"({"endpoint":"GET /list","min_ms":0,"max_ms":0,"reset_rate":1})",
      {{"endpoint", "GET /list"},
       {"min_ms", 0},
       {"max_ms", 0},
       {"per_unit_ms", 5},
       {"reset_rate", 1}});
  expect_state(
      R"({"endpoint":"GET /list","min_ms":0,"max_ms":1,"per_unit_ms":1000})",
      {{"endpoint", "GET /list"},
       {"min_ms", 0},
       {"max_ms", 1},
       {"per_unit_ms", 1000},
       {"reset_rate", 1}});
}

TEST_F(LatencyHandler, RejectsInvalidBodyWithoutChange) {
  for (const std::string fields :
       {R"("min_ms":0)", R"("max_ms":0)", R"("min_ms":2,"max_ms":1)",
        R"("min_ms":-1,"max_ms":1)", R"("min_ms":0,"max_ms":60001)",
        R"("min_ms":0,"max_ms":1.0)", R"("min_ms":"0","max_ms":1)",
        R"("min_ms":0,"max_ms":1,"max_ms":1)",
        R"("min_ms":0,"max_ms":1,"unknown":1)",
        R"("min_ms":0,"max_ms":1,"reset_rate":1.01)",
        R"("min_ms":0,"max_ms":1,"reset_rate":-0.01)",
        R"("min_ms":0,"max_ms":1,"reset_rate":"0")",
        R"("min_ms":0,"max_ms":1,"reset_rate":null)",
        R"("min_ms":0,"max_ms":1,"per_unit_ms":-1)",
        R"("min_ms":0,"max_ms":1,"per_unit_ms":1001)",
        R"("min_ms":0,"max_ms":1,"per_unit_ms":null)"}) {
    expect_error(R"({"endpoint":"GET /list",)" + fields + "}", 400,
                 "invalid_parameter");
  }
  expect_error("", 400, "invalid_parameter");
  expect_error(R"({"min_ms":0,"max_ms":1})", 400, "invalid_parameter");
  expect_error(R"({"endpoint":1,"min_ms":0,"max_ms":1})", 400,
               "invalid_parameter");
}

TEST_F(LatencyHandler, AppliesLimitsOfEachEndpoint) {
  expect_state(R"({"endpoint":"GET /locked","min_ms":200,"max_ms":200})",
               {{"endpoint", "GET /locked"},
                {"min_ms", 200},
                {"max_ms", 200},
                {"per_unit_ms", nullptr},
                {"reset_rate", 0}});
  const std::string over =
      R"({"endpoint":"GET /locked","min_ms":0,"max_ms":201})";
  expect_error(over, 400, "invalid_parameter");
  EXPECT_EQ(error_message(send(over)),
            "max_ms must be at most 200 for GET /locked");
  // 対応しない項目は、0 でも断る
  const std::string unsupported =
      R"({"endpoint":"GET /plain","min_ms":0,"max_ms":0,"per_unit_ms":0})";
  expect_error(unsupported, 400, "invalid_parameter");
  EXPECT_EQ(error_message(send(unsupported)),
            "per_unit_ms is not supported for GET /plain");
}

TEST_F(LatencyHandler, ReportsUnknownEndpointAfterCheckingBody) {
  for (const std::string endpoint :
       {"", "GET", "/plain", "GET /none", "get /plain", "POST /plain",
        "GET /plain ", "GET  /plain"}) {
    expect_error(R"({"endpoint":")" + endpoint + R"(","min_ms":0,"max_ms":1})",
                 404, "endpoint_not_found");
  }
  expect_error(R"({"endpoint":"GET /none","min_ms":2,"max_ms":1})", 400,
               "invalid_parameter");
}

}  // namespace
}  // namespace ghost::admin
