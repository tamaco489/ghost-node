#include "ghost/admin/clock_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <nlohmann/json.hpp>
#include <string>

#include "test_request.hpp"

namespace ghost::admin {
namespace {

using namespace std::chrono_literals;

class ManualClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return time; }

  TimePoint time = std::chrono::sys_days{2026y / 12 / 24} + 3h;
};

class ClockHandler : public ::testing::Test {
 protected:
  http::Response send(const std::string& body) const {
    return send_body(handler_, body);
  }

  // 200 で state を返し、state の now が今の時刻になるかを確かめる
  void expect_state(const std::string& body,
                    const nlohmann::json& state) const {
    SCOPED_TRACE(body);
    const http::Response response = send(body);
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(nlohmann::json::parse(response.body), state);
    EXPECT_EQ(nlohmann::json(sim::to_utc_text(clock_.now())), state.at("now"));
  }

  // 400 を返し、時刻が変わらないかを確かめる
  void expect_rejected(const std::string& body) const {
    SCOPED_TRACE(body);
    const auto before = clock_.now();
    const http::Response response = send(body);
    EXPECT_EQ(response.status, 400);
    EXPECT_EQ(error_code(response), "invalid_parameter");
    EXPECT_EQ(clock_.now(), before);
  }

  ManualClock base_;
  sim::AdjustableClock clock_{base_};
  server::Handler handler_ = clock_handler(clock_);
};

TEST_F(ClockHandler, StopsClockAtGivenTime) {
  expect_state(R"({"mode":"fixed","now":"2030-01-02T09:00:00.1239+09:00"})",
               {{"mode", "fixed"}, {"now", "2030-01-02T00:00:00.123Z"}});
  base_.time += 1h;
  EXPECT_EQ(sim::to_utc_text(clock_.now()), "2030-01-02T00:00:00.123Z");
}

TEST_F(ClockHandler, AccumulatesOffsetsAndKeepsRunning) {
  expect_state(R"({"mode":"offset","advance_seconds":3600})",
               {{"mode", "offset"}, {"now", "2026-12-24T04:00:00.000Z"}});
  base_.time += 1s;
  expect_state(R"({"mode":"offset","advance_seconds":3600})",
               {{"mode", "offset"}, {"now", "2026-12-24T05:00:01.000Z"}});
  expect_state(R"({"mode":"offset","advance_seconds":0})",
               {{"mode", "offset"}, {"now", "2026-12-24T05:00:01.000Z"}});
}

TEST_F(ClockHandler, StartsRunningFromFixedTime) {
  expect_state(R"({"mode":"fixed","now":"2030-01-01T00:00:00Z"})",
               {{"mode", "fixed"}, {"now", "2030-01-01T00:00:00.000Z"}});
  expect_state(R"({"mode":"offset","advance_seconds":315360000})",
               {{"mode", "offset"}, {"now", "2039-12-30T00:00:00.000Z"}});
  base_.time += 1s;
  EXPECT_EQ(sim::to_utc_text(clock_.now()), "2039-12-30T00:00:01.000Z");
}

TEST_F(ClockHandler, ReturnsToRealTime) {
  send(R"({"mode":"offset","advance_seconds":3600})");
  expect_state(R"({"mode":"real"})",
               {{"mode", "real"}, {"now", "2026-12-24T03:00:00.000Z"}});
}

TEST_F(ClockHandler, AcceptsBothEndsOfRange) {
  expect_state(R"({"mode":"fixed","now":"1970-01-01T00:00:00Z"})",
               {{"mode", "fixed"}, {"now", "1970-01-01T00:00:00.000Z"}});
  expect_state(R"({"mode":"fixed","now":"8999-12-31T23:59:59.999Z"})",
               {{"mode", "fixed"}, {"now", "8999-12-31T23:59:59.999Z"}});
}

TEST_F(ClockHandler, RejectsTimeOutsideRange) {
  for (const std::string now :
       {"1969-12-31T23:59:59.999Z", "1970-01-01T00:00:00+00:01",
        "9000-01-01T00:00:00Z", "8999-12-31T23:59:59-00:01",
        "0000-01-01T00:00:00+23:59", "9999-12-31T23:59:59-23:59"}) {
    expect_rejected(R"({"mode":"fixed","now":")" + now + R"("})");
  }
}

TEST_F(ClockHandler, RejectsOffsetBeyondRange) {
  send(R"({"mode":"fixed","now":"8999-12-31T23:59:58Z"})");
  expect_rejected(R"({"mode":"offset","advance_seconds":2})");
  expect_rejected(R"({"mode":"offset","advance_seconds":315360000})");
  // 断られたあとも、止まったままになる
  base_.time += 1h;
  EXPECT_EQ(sim::to_utc_text(clock_.now()), "8999-12-31T23:59:58.000Z");
  expect_state(R"({"mode":"offset","advance_seconds":1})",
               {{"mode", "offset"}, {"now", "8999-12-31T23:59:59.000Z"}});
  expect_rejected(R"({"mode":"offset","advance_seconds":1})");
}

TEST_F(ClockHandler, RejectsInvalidBodyWithoutChange) {
  send(R"({"mode":"offset","advance_seconds":60})");
  for (
      const std::string body :
      {"", "[]", "{}", R"({"mode":"Real"})", R"({"mode":1})",
       R"({"mode":null})", R"({"mode":"fixed"})", R"({"mode":"fixed","now":0})",
       R"({"mode":"fixed","now":""})",
       R"({"mode":"fixed","now":"2026-02-30T00:00:00Z"})",
       R"({"mode":"fixed","now":"2026-02-03T00:00:00"})",
       R"({"mode":"offset"})", R"({"mode":"offset","advance_seconds":-1})",
       R"({"mode":"offset","advance_seconds":1.0})",
       R"({"mode":"offset","advance_seconds":"1"})",
       R"({"mode":"offset","advance_seconds":315360001})",
       R"({"mode":"real","x":1})", R"({"mode":"real","mode":"real"})",
       // mode に合わない項目
       R"({"mode":"real","now":"2026-01-01T00:00:00Z"})",
       R"({"mode":"real","advance_seconds":1})",
       R"({"mode":"offset","advance_seconds":1,"now":"2026-01-01T00:00:00Z"})",
       R"({"mode":"fixed","now":"2026-01-01T00:00:00Z","advance_seconds":1})"}) {
    expect_rejected(body);
  }
}

TEST_F(ClockHandler, ExplainsWhichFieldIsWrong) {
  EXPECT_EQ(error_message(send(R"({"mode":"x"})")),
            R"(mode must be "fixed", "offset", or "real")");
  EXPECT_EQ(error_message(send(R"({"mode":1})")), "mode must be a string");
  EXPECT_EQ(
      error_message(send(R"({"mode":"fixed","now":"9999-01-01T00:00:00Z"})")),
      "now must be from 1970-01-01T00:00:00.000Z to "
      "8999-12-31T23:59:59.999Z");
}

}  // namespace
}  // namespace ghost::admin
