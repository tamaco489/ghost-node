#include "support/scenario_test.hpp"

#include <nlohmann/json.hpp>
#include <string>

#include "support/http_client.hpp"

namespace ghost::scenario {
namespace {

// 負荷用のすべてのエンドポイント。足したら、ここにも足す
constexpr auto kLoadEndpoints = {
    "GET /v1/health",
    "GET /v1/master/version",
    "GET /v1/master/items",
    "GET /v1/master/items/{item_id}",
    "GET /v1/master/quests",
    "GET /v1/notices",
    "GET /v1/events",
    "GET /v1/users/me",
    "POST /v1/auth/token/refresh",
    "POST /v1/limited-items/{limited_item_id}/reservations",
    "POST /v1/rankings/{event_id}/scores",
    "GET /v1/rankings/{event_id}/me",
};

}  // namespace

void ScenarioTest::SetUp() {
  HttpClient admin = admin_client();
  // ランキングのスコアは、1 万件を超える行を書くので戻さない。
  // 使うテストが、始めに自分で戻す
  const HttpResponse reset = admin.send(
      {.method = "POST",
       .path = "/admin/reset",
       .headers = {{"Content-Type", "application/json"}},
       .body = R"({"targets":["limited_items","clock","random","latency"]})"});
  ASSERT_EQ(reset.status, 204) << reset.body;
  // 初期化で戻る既定値は、0 とは限らない
  for (const std::string endpoint : kLoadEndpoints) {
    SCOPED_TRACE(endpoint);
    const HttpResponse latency = put(admin, "/admin/latency",
                                     nlohmann::json({{"endpoint", endpoint},
                                                     {"min_ms", 0},
                                                     {"max_ms", 0},
                                                     {"reset_rate", 0}})
                                         .dump());
    ASSERT_EQ(latency.status, 200) << latency.body;
  }
}

}  // namespace ghost::scenario
