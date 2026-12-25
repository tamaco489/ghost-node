#include "ghost/admin/fault_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <nlohmann/json.hpp>
#include <string>

#include "ghost/sim/random.hpp"
#include "test_request.hpp"

namespace ghost::admin {
namespace {

using namespace std::chrono_literals;

class FaultHandler : public ::testing::Test {
 protected:
  // 200 で state を返すかを確かめる
  void expect_state(const std::string& body,
                    const nlohmann::json& state) const {
    SCOPED_TRACE(body);
    const http::Response response = send_body(handler_, body);
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(nlohmann::json::parse(response.body), state);
  }

  // 400 を返し、設定と残りの回数が変わらないかを確かめる
  // 取り違えると、文章が合わずに失敗する
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  void expect_error(const std::string& body, const std::string& message) const {
    SCOPED_TRACE(body);
    const auto before = injection_.settings();
    const http::Response response = send_body(handler_, body);
    EXPECT_EQ(response.status, 400);
    EXPECT_EQ(error_code(response), "invalid_parameter");
    EXPECT_EQ(error_message(response), message);
    // 変えるたびに新しい塊になるので、同じ塊なら、何も変わっていない
    EXPECT_EQ(injection_.settings(), before);
    EXPECT_EQ(injection_.fail_next("plain"), 0);
    EXPECT_EQ(injection_.fail_next("timed"), 0);
  }

  sim::Random random_;
  sim::Injection injection_{random_,
                            {},
                            {{"plain", {}},
                             {"timed",
                              {.defaults = {.min_delay = 200ms,
                                            .max_delay = 800ms,
                                            .error_rate = 0.25,
                                            .timeout_rate = 0.5},
                               .timeout = 3s}}}};
  server::Handler handler_ = fault_handler(injection_);
};

TEST_F(FaultHandler, ChangesOnlyGivenFieldsAndReturnsState) {
  nlohmann::json state = {{"target", "timed"},
                          {"latency_ms", {{"min", 200}, {"max", 800}}},
                          {"error_rate", 0.25},
                          {"timeout_rate", 0.5},
                          {"fail_next", 0}};
  expect_state(R"({"target":"timed"})", state);
  state["latency_ms"] = {{"min", 0}, {"max", 60000}};
  expect_state(R"({"target":"timed","latency_ms":{"min":0,"max":60000}})",
               state);
  state["error_rate"] = 0.5;
  expect_state(R"({"target":"timed","error_rate":0.5})", state);
  state["fail_next"] = 1'000'000'000;
  expect_state(R"({"target":"timed","fail_next":1000000000})", state);
  state["timeout_rate"] = 0;
  expect_state(R"({"target":"timed","timeout_rate":0})", state);

  // ほかの対象は変わらない
  expect_state(R"({"target":"plain"})",
               {{"target", "plain"},
                {"latency_ms", {{"min", 0}, {"max", 0}}},
                {"error_rate", 0},
                {"timeout_rate", 0},
                {"fail_next", 0}});
}

TEST_F(FaultHandler, ReturnsRemainingFailNext) {
  static_cast<void>(send_body(handler_, R"({"target":"plain","fail_next":3})"));
  static_cast<void>(injection_.decide_call(*injection_.settings(), "plain"));
  const auto state =
      nlohmann::json::parse(send_body(handler_, R"({"target":"plain"})").body);
  EXPECT_EQ(state["fail_next"], 2);
}

TEST_F(FaultHandler, RejectsInvalidValuesWithoutChange) {
  constexpr auto kSum =
      "the sum of error_rate and timeout_rate must be at most 1";
  constexpr auto kTarget = "target must be one of plain, timed";
  constexpr auto kLatency = "latency_ms must be an object";
  constexpr auto kErrorRate = "error_rate must be a number from 0 to 1";
  constexpr auto kTimeoutRate = "timeout_rate must be a number from 0 to 1";
  constexpr auto kFailNext =
      "fail_next must be an integer from 0 to 1000000000";
  constexpr auto kMin = "latency_ms: min must be an integer from 0 to 60000";
  constexpr auto kMax = "latency_ms: max must be an integer from 0 to 60000";

  expect_error("", "request body is not valid JSON");
  expect_error("{}", "target is required");
  expect_error(R"({"target":1})", "target must be a string");
  for (const std::string target : {"", "Timed", "none"}) {
    expect_error(R"({"target":")" + target + R"(","fail_next":1})", kTarget);
  }

  struct Case {
    std::string fields;
    std::string message;
  };
  for (const auto& [fields, message] :
       {Case{R"("unknown":1)", R"(unexpected field "unknown" in request body)"},
        Case{R"("latency_ms":null)", kLatency},
        Case{R"("latency_ms":5)", kLatency},
        Case{R"("latency_ms":{"max":1})", "latency_ms: min is required"},
        Case{R"("latency_ms":{"min":1})", "latency_ms: max is required"},
        Case{R"("latency_ms":{"min":-1,"max":1})", kMin},
        Case{R"("latency_ms":{"min":0,"max":60001})", kMax},
        Case{R"("latency_ms":{"min":0,"max":1.0})", kMax},
        Case{R"("latency_ms":{"min":0,"max":1,"avg":1})",
             R"(latency_ms: unexpected field "avg" in request body)"},
        Case{R"("latency_ms":{"min":2,"max":1})",
             "latency_ms: min must not be greater than max"},
        Case{R"("error_rate":-0.01)", kErrorRate},
        Case{R"("error_rate":1.01)", kErrorRate},
        Case{R"("error_rate":null)", kErrorRate},
        Case{R"("timeout_rate":1.01)", kTimeoutRate},
        Case{R"("fail_next":-1)", kFailNext},
        Case{R"("fail_next":1000000001)", kFailNext},
        Case{R"("fail_next":1.0)", kFailNext},
        // 省いた方の、今の値とも足す
        Case{R"("error_rate":0.51,"fail_next":1)", kSum},
        Case{R"("timeout_rate":0.76)", kSum},
        Case{R"("error_rate":0.6,"timeout_rate":0.6)", kSum}}) {
    expect_error(R"({"target":"timed",)" + fields + "}", message);
  }
  // 対応しない項目は、0 でも断る
  expect_error(R"({"target":"plain","timeout_rate":0,"fail_next":1})",
               "timeout_rate is not supported for plain");
}

}  // namespace
}  // namespace ghost::admin
