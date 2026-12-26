#include "support/scenario_test.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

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
    "GET /v1/users/me/histories",
    "GET /v1/users/me/inventory",
    "DELETE /v1/users/me/inventory/{item_uid}",
    "POST /v1/items/{item_uid}/use",
    "GET /v1/users/me/presents",
    "POST /v1/presents/receive-all",
    "POST /v1/synthesis",
    "POST /v1/synthesis/bulk",
    "POST /v1/gacha/{gacha_id}/draws",
    "POST /v1/login-bonus",
    "GET /v1/users/me/quests",
    "POST /v1/quests/{quest_id}/start",
    "POST /v1/quests/{quest_id}/finish",
    "GET /v1/users/me/wallet",
    "GET /v1/users/me/stamina",
    "POST /v1/auth/token/refresh",
    "GET /v1/limited-items/{limited_item_id}",
    "POST /v1/limited-items/{limited_item_id}/reservations",
    "POST /v1/limited-items/{limited_item_id}/purchases",
    "GET /v1/guilds/{guild_id}",
    "POST /v1/guilds/{guild_id}/join",
    "POST /v1/guilds/{guild_id}/donations",
    "POST /v1/friends/requests",
    "GET /v1/raids/{raid_id}",
    "POST /v1/raids/{raid_id}/attacks",
    "POST /v1/rankings/{event_id}/scores",
    "GET /v1/rankings/{event_id}",
    "GET /v1/rankings/{event_id}/me",
    "POST /v1/rooms",
    "GET /v1/rooms/{room_id}",
    "POST /v1/rooms/{room_id}/join",
    "POST /v1/shop/paid-currency/purchases",
    "POST /v1/shop/receipts/verify",
};

// 遅延が件数に比例するもの。ほかのエンドポイントに per_unit_ms を送ると、400 に
// なる
constexpr auto kProportionalEndpoints = {
    "GET /v1/users/me/histories",
    "POST /v1/presents/receive-all",
    "POST /v1/synthesis/bulk",
};

}  // namespace

nlohmann::json default_faults() {
  return nlohmann::json::parse(R"([
    {"target":"database","latency_ms":{"min":0,"max":0},
     "error_rate":0,"timeout_rate":0,"fail_next":0},
    {"target":"payment","latency_ms":{"min":200,"max":800},
     "error_rate":0.02,"timeout_rate":0.005,"fail_next":0},
    {"target":"room_allocator","latency_ms":{"min":100,"max":500},
     "error_rate":0,"timeout_rate":0,"fail_next":0},
    {"target":"store","latency_ms":{"min":300,"max":1500},
     "error_rate":0.01,"timeout_rate":0,"fail_next":0}
  ])");
}

void ScenarioTest::SetUp() {
  HttpClient admin = admin_client();
  // ランキングのスコアは、1 万件を超える行を書くので戻さない。
  // 使うテストが、始めに自分で戻す
  const HttpResponse reset =
      admin.send({.method = "POST",
                  .path = "/admin/reset",
                  .headers = {{"Content-Type", "application/json"}},
                  .body = R"({"targets":["limited_items","guilds",)"
                          R"("friend_requests","raids","rooms","receipts",)"
                          R"("idempotency",)"
                          R"("clock","random","latency","faults"]})"});
  ASSERT_EQ(reset.status, 204) << reset.body;
  // 初期化で戻る既定値は、0 とは限らない
  for (const std::string endpoint : kLoadEndpoints) {
    SCOPED_TRACE(endpoint);
    nlohmann::json body = {{"endpoint", endpoint},
                           {"min_ms", 0},
                           {"max_ms", 0},
                           {"reset_rate", 0}};
    if (std::ranges::find(kProportionalEndpoints, endpoint) !=
        kProportionalEndpoints.end()) {
      body["per_unit_ms"] = 0;
    }
    const HttpResponse latency = put(admin, "/admin/latency", body.dump());
    ASSERT_EQ(latency.status, 200) << latency.body;
  }
  for (const std::string_view name : kFaultTargets) {
    const std::string target(name);
    SCOPED_TRACE(target);
    nlohmann::json body = {{"target", target},
                           {"latency_ms", {{"min", 0}, {"max", 0}}},
                           {"error_rate", 0},
                           {"fail_next", 0}};
    if (target == "payment") {
      body["timeout_rate"] = 0;
    }
    const HttpResponse faults = put(admin, "/admin/faults", body.dump());
    ASSERT_EQ(faults.status, 200) << faults.body;
  }
}

void ScenarioTest::reset_state(const std::vector<std::string>& targets) {
  const HttpResponse reset = admin_client().send(
      {.method = "POST",
       .path = "/admin/reset",
       .headers = {{"Content-Type", "application/json"}},
       .body = nlohmann::json({{"targets", targets}}).dump()});
  ASSERT_EQ(reset.status, 204) << reset.body;
}

void ScenarioTest::set_clock(const std::string& now) {
  const HttpResponse response =
      put(admin_, "/admin/clock",
          nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump());
  ASSERT_EQ(response.status, 200) << response.body;
}

void ScenarioTest::set_latency(const std::string& endpoint,
                               std::chrono::milliseconds min_delay,
                               std::chrono::milliseconds max_delay) {
  const HttpResponse response =
      put(admin_, "/admin/latency",
          nlohmann::json({{"endpoint", endpoint},
                          {"min_ms", min_delay.count()},
                          {"max_ms", max_delay.count()}})
              .dump());
  ASSERT_EQ(response.status, 200) << response.body;
}

void ScenarioTest::fail_next_database() {
  const HttpResponse response =
      put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})");
  ASSERT_EQ(response.status, 200) << response.body;
}

void ScenarioTest::change_user(std::int64_t user_id,
                               const nlohmann::json& change,
                               nlohmann::json* changed) {
  const HttpResponse response =
      put(admin_, "/admin/users/" + std::to_string(user_id), change.dump());
  ASSERT_EQ(response.status, 200) << response.body;
  if (changed != nullptr) {
    *changed = response.json();
  }
}

}  // namespace ghost::scenario
