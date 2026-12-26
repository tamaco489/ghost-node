#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/metrics.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

const std::string kHealth = "GET /v1/health";
const std::string kItem = "GET /v1/master/items/{item_id}";
constexpr auto kItemPath = "/v1/master/items/1001";

struct Timed {
  int status;
  steady_clock::duration elapsed;
};

Timed timed_get(HttpClient& client, const std::string& path) {
  const auto start = steady_clock::now();
  const int status = client.get(path).status;
  return {.status = status, .elapsed = steady_clock::now() - start};
}

class AdminSettings : public ScenarioTest {
 protected:
  static std::string latency_body(const std::string& endpoint, int delay_ms,
                                  double reset_rate) {
    return nlohmann::json({{"endpoint", endpoint},
                           {"min_ms", delay_ms},
                           {"max_ms", delay_ms},
                           {"reset_rate", reset_rate}})
        .dump();
  }

  void set_latency(const std::string& endpoint, int delay_ms,
                   double reset_rate) {
    const HttpResponse response = put(
        admin_, "/admin/latency", latency_body(endpoint, delay_ms, reset_rate));
    ASSERT_EQ(response.status, 200) << response.body;
    EXPECT_EQ(response.json(), nlohmann::json({{"endpoint", endpoint},
                                               {"min_ms", delay_ms},
                                               {"max_ms", delay_ms},
                                               {"per_unit_ms", nullptr},
                                               {"reset_rate", reset_rate}}));
  }

  // GET /admin/state の本文
  nlohmann::json state() {
    const HttpResponse response = admin_.get("/admin/state");
    EXPECT_EQ(response.status, 200) << response.body;
    EXPECT_EQ(response.header("content-type"), "application/json");
    return response.json();
  }

  HttpClient admin_ = admin_client();
};

// PUT /admin/faults の、全対象の既定値。target の昇順
const nlohmann::json kDefaultFaults = nlohmann::json::parse(R"([
  {"target":"database","latency_ms":{"min":0,"max":0},
   "error_rate":0,"timeout_rate":0,"fail_next":0},
  {"target":"payment","latency_ms":{"min":200,"max":800},
   "error_rate":0.02,"timeout_rate":0.005,"fail_next":0},
  {"target":"room_allocator","latency_ms":{"min":100,"max":500},
   "error_rate":0,"timeout_rate":0,"fail_next":0},
  {"target":"store","latency_ms":{"min":300,"max":1500},
   "error_rate":0.01,"timeout_rate":0,"fail_next":0}
])");

TEST_F(AdminSettings, DelaysOnlySuccessOfConfiguredEndpoint) {
  constexpr milliseconds kDelay{1000};
  ASSERT_NO_FATAL_FAILURE(set_latency(kItem, 1000, 0));
  HttpClient load = load_client();

  const Timed found = timed_get(load, kItemPath);
  EXPECT_EQ(found.status, 200);
  EXPECT_GE(found.elapsed, kDelay);

  const Timed invalid = timed_get(load, "/v1/master/items/abc");
  EXPECT_EQ(invalid.status, 400);
  EXPECT_LT(invalid.elapsed, kDelay);
  const Timed missing = timed_get(load, "/v1/master/items/99999");
  EXPECT_EQ(missing.status, 404);
  EXPECT_LT(missing.elapsed, kDelay);
  const Timed health = timed_get(load, "/v1/health");
  EXPECT_EQ(health.status, 200);
  EXPECT_LT(health.elapsed, kDelay);
}

TEST_F(AdminSettings, DelaysHealth) {
  constexpr milliseconds kDelay{300};
  ASSERT_NO_FATAL_FAILURE(set_latency(kHealth, 300, 0));
  HttpClient load = load_client();
  const Timed health = timed_get(load, "/v1/health");
  EXPECT_EQ(health.status, 200);
  EXPECT_GE(health.elapsed, kDelay);
}

// 遅延に上限があるエンドポイント。上限は、どれも 200 ミリ秒
TEST_F(AdminSettings, LimitsDelayOfEndpoints) {
  const auto status = [this](const std::string& endpoint, int max_ms) {
    return put(admin_, "/admin/latency",
               nlohmann::json(
                   {{"endpoint", endpoint}, {"min_ms", 0}, {"max_ms", max_ms}})
                   .dump())
        .status;
  };
  for (const std::string endpoint : {
           "POST /v1/guilds/{guild_id}/join",
           "POST /v1/guilds/{guild_id}/donations",
           "POST /v1/raids/{raid_id}/attacks",
           "POST /v1/rankings/{event_id}/scores",
           "POST /v1/rooms/{room_id}/join",
           "POST /v1/limited-items/{limited_item_id}/reservations",
           "POST /v1/limited-items/{limited_item_id}/purchases",
       }) {
    SCOPED_TRACE(endpoint);
    EXPECT_EQ(status(endpoint, 201), 400);
    EXPECT_EQ(status(endpoint, 200), 200);
  }
}

TEST_F(AdminSettings, ResetsConnectionAndCountsIt) {
  constexpr auto kClosed =
      R"(ghost_node_http_requests_total{method="GET",endpoint="/v1/health",status="499"})";
  constexpr auto kResets =
      R"(ghost_node_fault_injections_total{target="connection",kind="reset"})";
  constexpr int kRequests = 3;
  ASSERT_NO_FATAL_FAILURE(set_latency(kHealth, 0, 1));

  const MetricsSnapshot before(admin_);
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    // 使い回した接続では、libcurl が送り直す
    EXPECT_THROW(load_client().get("/v1/health"), TransportError);
  }
  const MetricsSnapshot after(admin_);
  EXPECT_EQ(after.value(kClosed) - before.value(kClosed), kRequests);
  EXPECT_EQ(after.value(kResets) - before.value(kResets), kRequests);
}

TEST_F(AdminSettings, RepeatsResultsOfSameSeed) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kHealth, 0, 0.5));
  // 32 件の、どれが切れたかを返す
  const auto resets = [this](int seed) {
    EXPECT_EQ(
        put(admin_, "/admin/random", R"({"seed":)" + std::to_string(seed) + "}")
            .status,
        204);
    std::vector<bool> results;
    for (int i = 0; i < 32; ++i) {
      try {
        results.push_back(load_client().get("/v1/health").status != 200);
      } catch (const TransportError&) {
        results.push_back(true);
      }
    }
    return results;
  };
  const auto first = resets(7);
  EXPECT_EQ(resets(7), first);
  EXPECT_NE(resets(8), first);
}

TEST_F(AdminSettings, ChangesClock) {
  const HttpResponse fixed =
      put(admin_, "/admin/clock",
          R"({"mode":"fixed","now":"2030-01-02T09:00:00.1239+09:00"})");
  EXPECT_EQ(fixed.status, 200);
  EXPECT_EQ(
      fixed.json(),
      nlohmann::json({{"mode", "fixed"}, {"now", "2030-01-02T00:00:00.123Z"}}));
  // Date ヘッダーは、時刻を切り替えても実時間のまま
  EXPECT_NE(load_client().get("/v1/health").header("date"),
            "Wed, 02 Jan 2030 00:00:00 GMT");

  // 止めた時刻から動き始めるので、応答の時刻は、進めた分より少しあとになる
  const HttpResponse offset = put(
      admin_, "/admin/clock", R"({"mode":"offset","advance_seconds":3600})");
  EXPECT_EQ(offset.status, 200);
  EXPECT_EQ(offset.json()["mode"], "offset");
  EXPECT_GE(offset.json()["now"].get<std::string>(),
            "2030-01-02T01:00:00.123Z");
  EXPECT_LT(offset.json()["now"].get<std::string>(),
            "2030-01-02T01:01:00.000Z");

  // 止めた時刻も、進めた分も残らない
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2090-01-01T00:00:00Z"})")
                .status,
            200);
  const HttpResponse real = put(admin_, "/admin/clock", R"({"mode":"real"})");
  EXPECT_EQ(real.status, 200);
  EXPECT_EQ(real.json()["mode"], "real");
  EXPECT_LT(real.json()["now"].get<std::string>(), "2030");
}

TEST_F(AdminSettings, RejectsInvalidBodiesWithoutChange) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kItem, 5, 0));
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-01T00:00:00Z"})")
                .status,
            200);

  struct Case {
    std::string path;
    std::string body;
  };
  for (const auto& [path, body] : {
           Case{"/admin/clock", ""},
           Case{"/admin/clock", R"({"mode":"real","unknown":1})"},
           Case{"/admin/clock", R"({"mode":"offset"})"},
           Case{"/admin/random", R"({"seed":9007199254740992})"},
           Case{"/admin/latency",
                R"({"endpoint":"GET /v1/master/items/{item_id}",)"
                R"("min_ms":0,"max_ms":60001,"reset_rate":1})"},
           Case{"/admin/latency",
                R"({"endpoint":"GET /v1/master/items/{item_id}",)"
                R"("min_ms":0,"max_ms":0,"per_unit_ms":0,"reset_rate":1})"},
       }) {
    SCOPED_TRACE(body);
    const HttpResponse response = put(admin_, path, body);
    EXPECT_TRUE(is_error(response, 400, "invalid_parameter"));
  }

  // 0 秒進めると、止まっていた時刻が分かる
  const HttpResponse clock =
      put(admin_, "/admin/clock", R"({"mode":"offset","advance_seconds":0})");
  EXPECT_TRUE(clock.json()["now"].get<std::string>().starts_with("2030-01-01"));
  // 省略した reset_rate は、今の値が返る
  const HttpResponse latency =
      put(admin_, "/admin/latency",
          R"({"endpoint":"GET /v1/master/items/{item_id}",)"
          R"("min_ms":5,"max_ms":5})");
  EXPECT_EQ(latency.json()["reset_rate"], 0);
}

TEST_F(AdminSettings, ReportsUnknownEndpoint) {
  for (const std::string endpoint : {"GET /v1/none", "GET /metrics"}) {
    SCOPED_TRACE(endpoint);
    EXPECT_TRUE(
        is_error(put(admin_, "/admin/latency", latency_body(endpoint, 0, 0)),
                 404, "endpoint_not_found"));
  }
}

// 本文の上限の 1 MiB まで、入れ子や値で埋める
TEST_F(AdminSettings, SurvivesHostileJson) {
  constexpr std::size_t kSize = std::size_t{1024} * 1024;
  std::string wide = R"({"seed":[0)";
  while (wide.size() + 4 <= kSize) {
    wide += ",0";
  }
  wide += "]}";
  for (const std::string& body : {std::string(kSize, '['), wide}) {
    EXPECT_TRUE(
        is_error(put(admin_, "/admin/random", body), 400, "invalid_parameter"));
  }
  EXPECT_EQ(admin_.get("/metrics").new_connections, 0);
}

TEST_F(AdminSettings, StateReturnsDefaultsAfterReset) {
  // 土台の SetUp はすべての遅延を 0 にする。既定が 0 でないエンドポイント
  // (予約など) だけが、既定と違うものとして 0 の値で出る
  const nlohmann::json before = state();
  EXPECT_FALSE(before["latencies"].empty());
  for (const nlohmann::json& latency : before["latencies"]) {
    EXPECT_EQ(latency["min_ms"], 0) << latency;
    EXPECT_EQ(latency["max_ms"], 0) << latency;
    EXPECT_EQ(latency["reset_rate"], 0) << latency;
  }

  ASSERT_EQ(admin_.send({.method = "POST", .path = "/admin/reset"}).status,
            204);
  const nlohmann::json after = state();
  EXPECT_EQ(after["clock"]["mode"], "real");
  EXPECT_EQ(after["seed"], 42);
  EXPECT_EQ(after["faults"], kDefaultFaults);
  EXPECT_EQ(after["latencies"], nlohmann::json::array());
}

// 順番は比べず、過不足を名前で出す
TEST_F(AdminSettings, FaultTargetsMatchServer) {
  const nlohmann::json current = state();
  std::set<std::string> server;
  for (const nlohmann::json& fault : current.at("faults")) {
    server.insert(fault.at("target").get<std::string>());
  }
  std::set<std::string> listed;
  for (const std::string_view target : kFaultTargets) {
    listed.emplace(target);
  }

  std::vector<std::string> missing;
  std::ranges::set_difference(server, listed, std::back_inserter(missing));
  std::vector<std::string> extra;
  std::ranges::set_difference(listed, server, std::back_inserter(extra));
  EXPECT_TRUE(missing.empty())
      << "kFaultTargets にない対象: " << nlohmann::json(missing);
  EXPECT_TRUE(extra.empty())
      << "サーバーにない kFaultTargets の対象: " << nlohmann::json(extra);
  EXPECT_EQ(kFaultTargets.size(), listed.size())
      << "kFaultTargets に重複がある";
}

TEST_F(AdminSettings, StateReturnsValuesSetByAdminEndpoints) {
  ASSERT_EQ(admin_.send({.method = "POST", .path = "/admin/reset"}).status,
            204);
  const HttpResponse clock =
      put(admin_, "/admin/clock",
          R"({"mode":"fixed","now":"2030-01-02T09:00:00+09:00"})");
  ASSERT_EQ(clock.status, 200);
  ASSERT_EQ(put(admin_, "/admin/random", R"({"seed":9007199254740991})").status,
            204);
  const HttpResponse faults = put(
      admin_, "/admin/faults",
      R"({"target":"payment","latency_ms":{"min":1,"max":2},"fail_next":3})");
  ASSERT_EQ(faults.status, 200);
  const HttpResponse latency =
      put(admin_, "/admin/latency", latency_body(kHealth, 5, 0.5));
  ASSERT_EQ(latency.status, 200);

  nlohmann::json expected_faults = kDefaultFaults;
  expected_faults[1] = faults.json();
  EXPECT_EQ(
      state(),
      nlohmann::json({{"clock", clock.json()},
                      {"seed", 9007199254740991},
                      {"faults", expected_faults},
                      {"latencies", nlohmann::json::array({latency.json()})}}));
}

TEST_F(AdminSettings, ReadingStateKeepsFailNextAndRandomStreams) {
  ASSERT_EQ(put(admin_, "/admin/faults", R"({"target":"store","fail_next":3})")
                .status,
            200);
  ASSERT_NO_FATAL_FAILURE(set_latency(kHealth, 0, 0.5));
  // 32 件の、どれが切れたかを返す。始める前に、reads の回数だけ状態を読む
  const auto resets = [this](int reads) {
    EXPECT_EQ(put(admin_, "/admin/random", R"({"seed":7})").status, 204);
    for (int i = 0; i < reads; ++i) {
      EXPECT_EQ(state()["faults"][3]["fail_next"], 3);
    }
    std::vector<bool> results;
    for (int i = 0; i < 32; ++i) {
      try {
        results.push_back(load_client().get("/v1/health").status != 200);
      } catch (const TransportError&) {
        results.push_back(true);
      }
    }
    return results;
  };
  const auto first = resets(0);
  EXPECT_EQ(resets(3), first);
}

TEST_F(AdminSettings, IsNotAvailableOnLoadPort) {
  HttpClient load = load_client();
  for (const std::string path :
       {"/admin/clock", "/admin/random", "/admin/latency"}) {
    SCOPED_TRACE(path);
    EXPECT_TRUE(is_error(put(load, path, "{}"), 404, "route_not_found"));
  }
  EXPECT_TRUE(is_error(load.get("/admin/state"), 404, "route_not_found"));
}

}  // namespace
}  // namespace ghost::scenario
