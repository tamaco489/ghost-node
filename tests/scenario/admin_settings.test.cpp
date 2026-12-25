#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/metrics.hpp"

namespace ghost::scenario {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

const std::string kHealth = "GET /v1/health";
const std::string kItem = "GET /v1/master/items/{item_id}";
constexpr auto kItemPath = "/v1/master/items/1001";

HttpResponse put(HttpClient& client, const std::string& path,
                 const std::string& body) {
  return client.send({.method = "PUT",
                      .path = path,
                      .headers = {{"Content-Type", "application/json"}},
                      .body = body});
}

struct Timed {
  int status;
  steady_clock::duration elapsed;
};

Timed timed_get(HttpClient& client, const std::string& path) {
  const auto start = steady_clock::now();
  const int status = client.get(path).status;
  return {.status = status, .elapsed = steady_clock::now() - start};
}

// 設定はサーバー全体に効くので、テストが途中で失敗しても、TearDown で既定に
// 戻す。
class AdminSettings : public ::testing::Test {
 protected:
  void TearDown() override {
    // 1 つの送信が失敗しても、残りを戻す
    for (const auto& [path, body] :
         std::vector<std::pair<std::string, std::string>>{
             {"/admin/latency", latency_body(kHealth, 0, 0)},
             {"/admin/latency", latency_body(kItem, 0, 0)},
             {"/admin/clock", R"({"mode":"real"})"},
             {"/admin/random", R"({"seed":42})"}}) {
      SCOPED_TRACE(body);
      try {
        const int status = put(admin_, path, body).status;
        EXPECT_EQ(status, path == "/admin/random" ? 204 : 200);
      } catch (const TransportError& error) {
        ADD_FAILURE() << error.what();
      }
    }
  }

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

  HttpClient admin_ = admin_client();
};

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

  // 止めた時刻から動き始めるので、応答の時刻は、進めた分より少しあとになる
  const HttpResponse offset = put(
      admin_, "/admin/clock", R"({"mode":"offset","advance_seconds":3600})");
  EXPECT_EQ(offset.status, 200);
  EXPECT_EQ(offset.json()["mode"], "offset");
  EXPECT_GE(offset.json()["now"].get<std::string>(),
            "2030-01-02T01:00:00.123Z");
  EXPECT_LT(offset.json()["now"].get<std::string>(),
            "2030-01-02T01:01:00.000Z");

  const HttpResponse real = put(admin_, "/admin/clock", R"({"mode":"real"})");
  EXPECT_EQ(real.status, 200);
  EXPECT_EQ(real.json()["mode"], "real");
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
           Case{"/admin/clock", R"({"mode":"offset","advance_seconds":1.0})"},
           Case{"/admin/random", R"({"seed":9007199254740992})"},
           Case{"/admin/random", R"({"seed":1,"seed":2})"},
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

TEST_F(AdminSettings, IsNotAvailableOnLoadPort) {
  HttpClient load = load_client();
  for (const std::string path :
       {"/admin/clock", "/admin/random", "/admin/latency"}) {
    SCOPED_TRACE(path);
    EXPECT_TRUE(is_error(put(load, path, "{}"), 404, "route_not_found"));
  }
}

}  // namespace
}  // namespace ghost::scenario
