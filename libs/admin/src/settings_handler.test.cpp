#include "ghost/admin/settings_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>

#include "ghost/admin/clock_handler.hpp"
#include "ghost/admin/fault_handler.hpp"
#include "ghost/admin/latency_handler.hpp"
#include "ghost/admin/random_handler.hpp"
#include "ghost/admin/reset_handler.hpp"
#include "test_request.hpp"

namespace ghost::admin {
namespace {

using namespace std::chrono_literals;

class FixedBase final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override {
    return std::chrono::sys_days{2026y / 12 / 24} + 3h;
  }
};

// 既定のままの呼び出し先の設定
const nlohmann::json kDefaultFaults =
    nlohmann::json::array({{{"target", "plain"},
                            {"latency_ms", {{"min", 0}, {"max", 0}}},
                            {"error_rate", 0},
                            {"timeout_rate", 0},
                            {"fail_next", 0}},
                           {{"target", "timed"},
                            {"latency_ms", {{"min", 200}, {"max", 800}}},
                            {"error_rate", 0.25},
                            {"timeout_rate", 0.5},
                            {"fail_next", 0}}});

class SettingsHandler : public ::testing::Test {
 protected:
  nlohmann::json read() const {
    const http::Response response = send_body(handler_, "");
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(response.content_type, "application/json");
    return nlohmann::json::parse(response.body);
  }

  // 200 を返した本文
  static nlohmann::json put(const server::Handler& handler,
                            const std::string& body) {
    SCOPED_TRACE(body);
    const http::Response response = send_body(handler, body);
    EXPECT_EQ(response.status, 200);
    return nlohmann::json::parse(response.body);
  }

  const FixedBase base_;
  sim::AdjustableClock clock_{base_};
  sim::Random random_;
  sim::Injection injection_{
      random_,
      {{"GET /a", {.defaults = {.min_delay = 2ms, .max_delay = 3ms}}},
       {"GET /b", {.unit_delay_limit = 10ms}},
       {"GET /c", {}}},
      {{"plain", {}},
       {"timed",
        {.defaults = {.min_delay = 200ms,
                      .max_delay = 800ms,
                      .error_rate = 0.25,
                      .timeout_rate = 0.5},
         .timeout = 3s}}}};
  const server::Handler handler_ =
      settings_handler(clock_, random_, injection_);
};

TEST_F(SettingsHandler, ReturnsDefaults) {
  EXPECT_EQ(
      read(),
      nlohmann::json(
          {{"clock", {{"mode", "real"}, {"now", "2026-12-24T03:00:00.000Z"}}},
           {"seed", 42},
           {"faults", kDefaultFaults},
           {"latencies", nlohmann::json::array()}}));
}

TEST_F(SettingsHandler, ReturnsWhatChangingHandlersReturned) {
  const auto clock = clock_handler(clock_);
  const auto faults = fault_handler(injection_);
  const auto latency = latency_handler(injection_);

  const nlohmann::json fixed =
      put(clock, R"({"mode":"fixed","now":"2030-01-02T09:00:00.123+09:00"})");
  EXPECT_EQ(read()["clock"], fixed);
  // 0 秒進めても、動き方は offset になる
  const nlohmann::json offset =
      put(clock, R"({"mode":"offset","advance_seconds":0})");
  EXPECT_EQ(offset["mode"], "offset");
  EXPECT_EQ(read()["clock"], offset);
  const nlohmann::json real = put(clock, R"({"mode":"real"})");
  EXPECT_EQ(read()["clock"], real);

  constexpr std::int64_t kMaxSeed = (std::int64_t{1} << 53U) - 1;
  EXPECT_EQ(send_body(random_handler(random_),
                      R"({"seed":)" + std::to_string(kMaxSeed) + "}")
                .status,
            204);
  EXPECT_EQ(read()["seed"], kMaxSeed);

  const nlohmann::json timed =
      put(faults,
          R"({"target":"timed","latency_ms":{"min":1,"max":2},"fail_next":3})");
  nlohmann::json expected_faults = kDefaultFaults;
  expected_faults[1] = timed;
  EXPECT_EQ(read()["faults"], expected_faults);

  const nlohmann::json b =
      put(latency,
          R"({"endpoint":"GET /b","min_ms":0,"max_ms":0,"per_unit_ms":4})");
  const nlohmann::json c = put(
      latency, R"({"endpoint":"GET /c","min_ms":5,"max_ms":6,"reset_rate":1})");
  EXPECT_EQ(read()["latencies"], nlohmann::json::array({b, c}));
}

TEST_F(SettingsHandler, ListsOnlyEndpointsDifferentFromDefaults) {
  const auto latency = latency_handler(injection_);
  // 既定と同じ値を入れ直したものは、変えていないとみなす
  static_cast<void>(
      put(latency, R"({"endpoint":"GET /a","min_ms":2,"max_ms":3})"));
  EXPECT_EQ(read()["latencies"], nlohmann::json::array());

  // 既定と 1 つでも違えば返す
  for (const std::string body :
       {R"({"endpoint":"GET /a","min_ms":1,"max_ms":3})",
        R"({"endpoint":"GET /a","min_ms":2,"max_ms":4})",
        R"({"endpoint":"GET /a","min_ms":2,"max_ms":3,"reset_rate":0.5})"}) {
    SCOPED_TRACE(body);
    const nlohmann::json changed = put(latency, body);
    EXPECT_EQ(read()["latencies"], nlohmann::json::array({changed}));
    static_cast<void>(
        put(latency,
            R"({"endpoint":"GET /a","min_ms":2,"max_ms":3,"reset_rate":0})"));
  }
  const nlohmann::json per_unit =
      put(latency,
          R"({"endpoint":"GET /b","min_ms":0,"max_ms":0,"per_unit_ms":1})");
  EXPECT_EQ(read()["latencies"], nlohmann::json::array({per_unit}));
}

TEST_F(SettingsHandler, ReturnsDefaultsAfterReset) {
  clock_.set_fixed(std::chrono::sys_days{2030y / 1 / 1});
  random_.reseed(7);
  EXPECT_EQ(injection_.change_endpoint("GET /c", {.reset_rate = 1.0}),
            sim::ChangeResult::kChanged);
  EXPECT_EQ(injection_.change_target("plain", {.fail_next = 2}),
            sim::ChangeResult::kChanged);
  const nlohmann::json before = read();
  ASSERT_NE(before["latencies"], nlohmann::json::array());

  ranking::TopCache ranking_cache;
  // 限定アイテムは DB を使うので、ほかの対象だけを戻す
  const http::Response reset =
      send_body(reset_handler(clock_, random_, injection_, ranking_cache),
                R"({"targets":["clock","random","latency","faults"]})");
  EXPECT_EQ(reset.status, 204);
  const nlohmann::json after = read();
  EXPECT_EQ(after["clock"]["mode"], "real");
  EXPECT_EQ(after["seed"], 42);
  EXPECT_EQ(after["faults"], kDefaultFaults);
  EXPECT_EQ(after["latencies"], nlohmann::json::array());
}

TEST_F(SettingsHandler, ReadingKeepsFailNextAndRandomStreams) {
  EXPECT_EQ(injection_.change_target("timed", {.fail_next = 3}),
            sim::ChangeResult::kChanged);
  random_.reseed(9);
  sim::Random untouched(9);
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(read()["faults"][1]["fail_next"], 3);
  }
  EXPECT_EQ(injection_.fail_next("timed"), 3);
  // 読んだあとも、同じシードの列の初めから引ける
  constexpr std::int64_t kMax = 1'000'000'000'000;
  for (const char* name : {"a", "call_result:timed", "latency:GET /a"}) {
    SCOPED_TRACE(name);
    EXPECT_EQ(random_.uniform(name, 0, kMax), untouched.uniform(name, 0, kMax));
  }
}

}  // namespace
}  // namespace ghost::admin
