#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <tuple>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/request.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using std::chrono::steady_clock;

constexpr std::int64_t kSlotCount = 1200;
// 期限を切らせて生成したユーザー
constexpr std::int64_t kExpiredUser = 1011;

class Inventory : public ScenarioTest {
 protected:
  HttpResponse send(const std::string& query,
                    std::int64_t user_id = kManyInventoriesUser) {
    return load_.send(
        authorized_request(user_id, "GET", "/v1/users/me/inventory" + query));
  }

  // 全ページを順に読み、枠を返った順に並べる。
  // どのページの件数も、total と同じになることを確かめる。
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

  HttpClient load_ = load_client();
};

TEST_F(Inventory, ReadsEverySlotOnceAcrossPages) {
  const nlohmann::json rows = read_all("", 20, kSlotCount);
  const auto key = [](const nlohmann::json& row) {
    return std::tuple(row.at("item_id").get<std::int64_t>(),
                      row.at("item_uid").get<std::int64_t>());
  };
  // 必ず前の枠より大きければ、重複もない
  for (std::size_t i = 1; i < rows.size(); ++i) {
    ASSERT_LT(key(rows.at(i - 1)), key(rows.at(i))) << i;
  }
}

TEST_F(Inventory, RejectsInvalidQuery) {
  EXPECT_TRUE(is_error(send("?category=other"), 400, "invalid_parameter"));
}

TEST_F(Inventory, RejectsUnauthenticatedRequestFirst) {
  EXPECT_TRUE(is_error(load_.get("/v1/users/me/inventory?category=other"), 401,
                       "unauthorized"));
  EXPECT_TRUE(
      is_error(send("?category=other", kExpiredUser), 401, "token_expired"));
}

TEST_F(Inventory, WaitsOnlyForSuccess) {
  constexpr std::chrono::milliseconds kDelay{2000};
  ASSERT_NO_FATAL_FAILURE(set_latency("GET /v1/users/me/inventory",
                                      std::chrono::milliseconds{2000}));
  const auto start = steady_clock::now();
  EXPECT_EQ(send("?category=other").status, 400);
  EXPECT_EQ(send("", kExpiredUser).status, 401);
  EXPECT_LT(steady_clock::now() - start, kDelay);
  const auto delayed = steady_clock::now();
  EXPECT_EQ(send("").status, 200);
  EXPECT_GE(steady_clock::now() - delayed, kDelay);
}

}  // namespace
}  // namespace ghost::scenario
