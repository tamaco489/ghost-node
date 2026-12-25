#include <gtest/gtest.h>

#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "support/http_client.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

class Events : public ScenarioTest {
 protected:
  // サーバーの時刻を now で止めて読む。
  HttpResponse get_at(const std::string& now) {
    const HttpResponse clock =
        put(admin_, "/admin/clock",
            nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump());
    EXPECT_EQ(clock.status, 200) << clock.body;
    return client_.get("/v1/events");
  }

  HttpClient admin_ = admin_client();
  HttpClient client_ = load_client();
};

std::vector<int> ids_of(const HttpResponse& response) {
  std::vector<int> ids;
  const nlohmann::json body = response.json();
  for (const nlohmann::json& event : body.at("data")) {
    ids.push_back(event.at("id").get<int>());
  }
  return ids;
}

TEST_F(Events, ReturnsEventFields) {
  const HttpResponse response = get_at("2050-01-01T00:00:00Z");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_FALSE(response.header("etag").has_value());
  const nlohmann::json body = response.json();
  ASSERT_EQ(body.at("data").size(), 3U);
  EXPECT_EQ(body.at("data").at(0),
            nlohmann::json({{"id", 1},
                            {"name", "年末スコアアタック"},
                            {"type", "ranking"},
                            {"starts_at", "2000-01-01T00:00:00.000Z"},
                            {"ends_at", "2099-12-31T23:59:59.000Z"}}));
  EXPECT_EQ(body.at("data").at(1).at("type"), "raid");
  EXPECT_EQ(body.at("data").at(2).at("type"), "limited_sale");
}

// 期間は db/master/events.csv の値。2 は 2099 年に始まり、3 は 2000
// 年に終わる。
TEST_F(Events, ChangesAtStartAndEnd) {
  struct Case {
    std::string now;
    std::vector<int> ids;
  };
  for (const Case& expected :
       {Case{.now = "1999-12-31T23:59:59Z", .ids = {}},
        Case{.now = "2000-01-01T00:00:00Z", .ids = {1, 3, 4, 5}},
        Case{.now = "2000-12-31T23:59:58Z", .ids = {1, 3, 4, 5}},
        Case{.now = "2000-12-31T23:59:59Z", .ids = {1, 4, 5}},
        Case{.now = "2098-12-31T23:59:59Z", .ids = {1, 4, 5}},
        Case{.now = "2099-01-01T00:00:00Z", .ids = {1, 4, 5, 2}},
        Case{.now = "2099-12-31T23:59:58Z", .ids = {1, 4, 5, 2}},
        Case{.now = "2099-12-31T23:59:59Z", .ids = {}}}) {
    SCOPED_TRACE(expected.now);
    const HttpResponse response = get_at(expected.now);
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(ids_of(response), expected.ids);
  }
  // 1 件もないときは、null ではなく空の配列を返す
  EXPECT_EQ(client_.get("/v1/events").body, R"({"data":[]})");
}

TEST_F(Events, DelaysResponse) {
  constexpr std::chrono::milliseconds kDelay{200};
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"GET /v1/events","min_ms":200,"max_ms":200})")
                .status,
            200);
  const auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(client_.get("/v1/events").status, 200);
  EXPECT_GE(std::chrono::steady_clock::now() - start, kDelay);
}

}  // namespace
}  // namespace ghost::scenario
