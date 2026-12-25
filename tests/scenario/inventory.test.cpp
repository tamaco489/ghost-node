#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <tuple>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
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
        {.path = "/v1/users/me/inventory" + query,
         .headers = {
             {"Authorization", "Bearer user-" + std::to_string(user_id)}}});
  }

  // 全ページを順に読み、枠を返った順に並べる。どのページの件数も、total と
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

TEST_F(Inventory, FiltersByCategory) {
  std::map<std::int64_t, std::string> categories;
  const nlohmann::json items = load_.get("/v1/master/items").json();
  for (const auto& item : items.at("data")) {
    categories.emplace(item.at("id").get<std::int64_t>(),
                       item.at("category").get<std::string>());
  }
  const nlohmann::json rows = read_all("", 100, kSlotCount);
  std::size_t total = 0;
  for (const std::string category :
       {"weapon", "armor", "material", "consumable"}) {
    SCOPED_TRACE(category);
    nlohmann::json expected = nlohmann::json::array();
    for (const auto& row : rows) {
      if (categories.at(row.at("item_id").get<std::int64_t>()) == category) {
        expected.push_back(row);
      }
    }
    EXPECT_FALSE(expected.empty());
    EXPECT_EQ(read_all("&category=" + category, 100,
                       static_cast<std::int64_t>(expected.size())),
              expected);
    total += expected.size();
  }
  EXPECT_EQ(total, rows.size());
}

TEST_F(Inventory, RejectsInvalidQuery) {
  for (const std::string query :
       {"?category=", "?category=other", "?category=Weapon",
        "?category=weapon&category=weapon", "?page=0", "?page=x",
        "?page=1&page=1", "?page_size=0", "?page_size=101"}) {
    SCOPED_TRACE(query);
    EXPECT_TRUE(is_error(send(query), 400, "invalid_parameter"));
  }
}

TEST_F(Inventory, RejectsUnauthenticatedRequestFirst) {
  EXPECT_TRUE(is_error(load_.get("/v1/users/me/inventory?category=other"), 401,
                       "unauthorized"));
  EXPECT_TRUE(
      is_error(send("?category=other", kExpiredUser), 401, "token_expired"));
}

TEST_F(Inventory, DelaysOnlySuccess) {
  constexpr std::chrono::milliseconds kDelay{2000};
  HttpClient admin = admin_client();
  ASSERT_EQ(put(admin, "/admin/latency",
                R"({"endpoint":"GET /v1/users/me/inventory",)"
                R"("min_ms":2000,"max_ms":2000})")
                .status,
            200);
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
