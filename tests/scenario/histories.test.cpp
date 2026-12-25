#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <tuple>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

const std::string kEndpoint = "GET /v1/users/me/histories";
constexpr std::int64_t kHistoryCount = 2000;
// 期限を切らせて生成したユーザー
constexpr std::int64_t kExpiredUser = 1011;

class Histories : public ScenarioTest {
 protected:
  HttpResponse send(const std::string& query,
                    std::int64_t user_id = kManyHistoriesUser) {
    return load_.send(
        {.path = "/v1/users/me/histories" + query,
         .headers = {
             {"Authorization", "Bearer user-" + std::to_string(user_id)}}});
  }

  // 全ページを順に読み、行を返った順に並べる。どのページの件数も、total と
  // 同じになることを確かめる。
  nlohmann::json read_all(const std::string& filter, std::int64_t page_size,
                          std::int64_t total) {
    nlohmann::json rows = nlohmann::json::array();
    const std::int64_t pages = (total + page_size - 1) / page_size;
    for (std::int64_t page = 1; page <= pages + 1; ++page) {
      SCOPED_TRACE(page);
      const HttpResponse response =
          send("?page=" + std::to_string(page) +
               "&page_size=" + std::to_string(page_size) + filter);
      EXPECT_EQ(response.status, 200) << response.body;
      const nlohmann::json body = response.json();
      EXPECT_EQ(body.at("pagination"),
                nlohmann::json({{"page", page},
                                {"page_size", page_size},
                                {"total_count", total}}));
      // 最後のページの次は、空になる
      EXPECT_EQ(body.at("data").empty(), page > pages);
      rows.insert(rows.end(), body.at("data").begin(), body.at("data").end());
    }
    EXPECT_EQ(static_cast<std::int64_t>(rows.size()), total);
    return rows;
  }

  // 1 件送り、200 が届くまでの時間を返す。
  steady_clock::duration elapsed(std::int64_t page) {
    const auto start = steady_clock::now();
    EXPECT_EQ(send("?page=" + std::to_string(page)).status, 200);
    return steady_clock::now() - start;
  }

  nlohmann::json set_latency(const nlohmann::json& settings) {
    nlohmann::json body = settings;
    body["endpoint"] = kEndpoint;
    const HttpResponse response = put(admin_, "/admin/latency", body.dump());
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  HttpClient load_ = load_client();
  HttpClient admin_ = admin_client();
};

TEST_F(Histories, ReadsEveryRowOnceAcrossPages) {
  const nlohmann::json rows = read_all("", 20, kHistoryCount);
  const auto key = [](const nlohmann::json& row) {
    return std::tuple(row.at("created_at").get<std::string>(),
                      row.at("id").get<std::int64_t>());
  };
  // 必ず前の行より小さければ、重複もない
  for (std::size_t i = 1; i < rows.size(); ++i) {
    ASSERT_GT(key(rows.at(i - 1)), key(rows.at(i))) << i;
  }
}

TEST_F(Histories, FiltersByType) {
  const nlohmann::json rows = read_all("", 100, kHistoryCount);
  std::size_t total = 0;
  for (const std::string type : {"gacha", "paid_currency_purchase",
                                 "limited_item_purchase", "synthesis"}) {
    SCOPED_TRACE(type);
    nlohmann::json expected = nlohmann::json::array();
    for (const auto& row : rows) {
      if (row.at("type") == type) {
        expected.push_back(row);
      }
    }
    EXPECT_FALSE(expected.empty());
    EXPECT_EQ(read_all("&type=" + type, 100,
                       static_cast<std::int64_t>(expected.size())),
              expected);
    total += expected.size();
  }
  EXPECT_EQ(total, rows.size());
}

TEST_F(Histories, RejectsInvalidQuery) {
  for (const std::string query :
       {"?type=", "?type=other", "?type=Gacha", "?type=gacha&type=gacha",
        "?page=0", "?page=x", "?page=1&page=1", "?page_size=0",
        "?page_size=101"}) {
    SCOPED_TRACE(query);
    EXPECT_TRUE(is_error(send(query), 400, "invalid_parameter"));
  }
}

TEST_F(Histories, RejectsUnauthenticatedRequestFirst) {
  EXPECT_TRUE(is_error(load_.get("/v1/users/me/histories?type=other"), 401,
                       "unauthorized"));
  EXPECT_TRUE(
      is_error(send("?type=other", kExpiredUser), 401, "token_expired"));
}

TEST_F(Histories, DelaysInProportionToPageNumber) {
  EXPECT_EQ(set_latency({{"min_ms", 50}, {"max_ms", 50}, {"per_unit_ms", 100}})
                .at("per_unit_ms"),
            100);
  EXPECT_GE(elapsed(1), milliseconds{150});
  EXPECT_GE(elapsed(4), milliseconds{450});
  // 比例する分は 500 ミリ秒で止まる。止まらなければ、クライアントの時間切れに
  // なる
  EXPECT_GE(elapsed(1'000'000), milliseconds{550});
}

TEST_F(Histories, DelaysOnlySuccess) {
  constexpr milliseconds kDelay{2000};
  set_latency({{"min_ms", 2000}, {"max_ms", 2000}});
  const auto start = steady_clock::now();
  EXPECT_EQ(send("?type=other").status, 400);
  EXPECT_EQ(send("", kExpiredUser).status, 401);
  EXPECT_LT(steady_clock::now() - start, kDelay);
  EXPECT_GE(elapsed(1), kDelay);
}

TEST_F(Histories, SlowsDownLaterPagesByDefault) {
  ASSERT_EQ(admin_.send({.method = "POST", .path = "/admin/reset"}).status,
            204);
  // 5 ミリ秒に、ページ番号 × 2 ミリ秒を足す
  EXPECT_GE(elapsed(1), milliseconds{7});
  EXPECT_GE(elapsed(100), milliseconds{205});
  EXPECT_GE(elapsed(1000), milliseconds{505});
  // 省いた per_unit_ms は、今の値が返る
  EXPECT_EQ(set_latency({{"min_ms", 5}, {"max_ms", 5}}).at("per_unit_ms"), 2);
}

}  // namespace
}  // namespace ghost::scenario
