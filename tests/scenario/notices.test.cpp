#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>

#include "support/http_client.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

// db/master/notices.csv の 21 の公開時刻と、その 1 秒前。1〜20 は公開済みで、
// 22 はまだ公開前になる
const std::string kJustBefore = "2098-12-31T23:59:59Z";
const std::string kPublished = "2099-01-01T00:00:00Z";

class Notices : public ScenarioTest {
 protected:
  static void set_clock(const std::string& now) {
    HttpClient admin = admin_client();
    const HttpResponse response =
        put(admin, "/admin/clock",
            nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  HttpResponse get_if_none_match(const std::string& etag) {
    return client_.send(
        {.path = "/v1/notices", .headers = {{"If-None-Match", etag}}});
  }

  HttpClient client_ = load_client();
};

TEST_F(Notices, AppearsAtPublishedTimeWithNewEtag) {
  ASSERT_NO_FATAL_FAILURE(set_clock(kJustBefore));
  const HttpResponse before = client_.get("/v1/notices");
  EXPECT_EQ(before.status, 200);
  EXPECT_EQ(before.header("content-type"), "application/json");
  const nlohmann::json old_data = before.json().at("data");
  ASSERT_EQ(old_data.size(), 20U);
  // 新しい順
  for (std::size_t i = 0; i < old_data.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(old_data.at(i).at("id"), 20 - i);
  }
  EXPECT_EQ(
      old_data.at(0),
      nlohmann::json({{"id", 20},
                      {"title", "年末イベント開催のお知らせ"},
                      {"body", "12 月 24 日から年末イベントを開催します。"},
                      {"published_at", "2026-12-24T03:00:00.000Z"}}));
  const std::string old_etag = before.header("etag").value_or("");
  // 引用符と、12 桁
  EXPECT_EQ(old_etag.size(), 14U) << old_etag;

  ASSERT_NO_FATAL_FAILURE(set_clock(kPublished));
  // 前の ETag を付けても、内容が変わったので本文が返る
  const HttpResponse after = get_if_none_match(old_etag);
  EXPECT_EQ(after.status, 200);
  const nlohmann::json new_data = after.json().at("data");
  ASSERT_EQ(new_data.size(), 21U);
  EXPECT_EQ(new_data.at(0).at("id"), 21);
  EXPECT_EQ(new_data.at(0).at("published_at"), "2099-01-01T00:00:00.000Z");
  EXPECT_NE(after.header("etag").value_or(""), old_etag);
}

TEST_F(Notices, ReturnsNotModifiedWhenEtagMatches) {
  ASSERT_NO_FATAL_FAILURE(set_clock(kPublished));
  const std::string etag =
      client_.get("/v1/notices").header("etag").value_or("");
  ASSERT_FALSE(etag.empty());
  for (const std::string& condition :
       {etag, "W/" + etag, "\"other\", " + etag, std::string("*")}) {
    SCOPED_TRACE(condition);
    const HttpResponse response = get_if_none_match(condition);
    EXPECT_EQ(response.status, 304);
    EXPECT_TRUE(response.body.empty());
    EXPECT_EQ(response.header("etag"), etag);
  }
}

TEST_F(Notices, DelaysBodyAndNotModified) {
  constexpr std::chrono::milliseconds kDelay{200};
  HttpClient admin = admin_client();
  ASSERT_EQ(put(admin, "/admin/latency",
                R"({"endpoint":"GET /v1/notices","min_ms":200,"max_ms":200})")
                .status,
            200);
  const auto expect_delayed = [&](const std::string& condition, int status) {
    SCOPED_TRACE(status);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(get_if_none_match(condition).status, status);
    EXPECT_GE(std::chrono::steady_clock::now() - start, kDelay);
  };
  expect_delayed("\"other\"", 200);
  expect_delayed("*", 304);
}

}  // namespace
}  // namespace ghost::scenario
