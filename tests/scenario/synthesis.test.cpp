#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

constexpr std::int64_t kUser = kSynthesisUsers.first;
const std::string kSingle = "/v1/synthesis";
const std::string kBulk = "/v1/synthesis/bulk";

// マスターの値。鉄鉱石 10 個とコイン 5000 で、70% の率で鋼の剣を作る
constexpr std::int64_t kRecipe = 1;
constexpr std::int64_t kStone = 3001;
constexpr std::int64_t kSword = 1002;
constexpr std::int64_t kStoneCost = 10;
constexpr std::int64_t kCoinsCost = 5000;

HttpRequest request_of(const std::string& path, const nlohmann::json& body) {
  return {.method = "POST",
          .path = path,
          .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)},
                      {"Content-Type", "application/json"}},
          .body = body.dump()};
}

HttpRequest single_request(std::int64_t recipe_id = kRecipe) {
  return request_of(kSingle, {{"recipe_id", recipe_id}});
}

HttpRequest bulk_request(std::int64_t count) {
  return request_of(kBulk, {{"recipe_id", kRecipe}, {"count", count}});
}

class Synthesis : public ScenarioTest {
 protected:
  // 時刻を止め、その時刻では切れない期限を付ける
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:00:00Z"));
    change_user({{"access_token_expires_at", "2099-12-31T23:59:59Z"}});
  }

  void set_clock(const std::string& now) {
    ASSERT_EQ(put(admin_, "/admin/clock",
                  nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump())
                  .status,
              200);
  }

  void change_user(const nlohmann::json& change) {
    const HttpResponse response =
        put(admin_, "/admin/users/" + std::to_string(kUser), change.dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  struct Stock {
    std::int64_t stones;
    std::int64_t coins;
  };
  // 所持品を素材だけにし、コインと合わせて置き換える。
  void give(const Stock& stock) {
    nlohmann::json slot = {{"item_id", kStone}, {"quantity", stock.stones}};
    change_user({{"wallet", {{"coins", stock.coins}}},
                 {"inventory", nlohmann::json::array({std::move(slot)})}});
  }

  void reseed(int seed) {
    ASSERT_EQ(
        put(admin_, "/admin/random", nlohmann::json({{"seed", seed}}).dump())
            .status,
        204);
  }

  nlohmann::json get(const std::string& path) {
    const HttpResponse response =
        load_.send({.path = path,
                    .headers = {{"Authorization",
                                 "Bearer user-" + std::to_string(kUser)}}});
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  std::int64_t coins() { return get("/v1/users/me/wallet").at("coins"); }

  // アイテムの数の合計
  std::int64_t owned(std::int64_t item_id) {
    std::int64_t total = 0;
    // 範囲 for に直接書くと、応答がループの前に消える
    const nlohmann::json page = get("/v1/users/me/inventory?page_size=100");
    for (const auto& slot : page.at("data")) {
      if (slot.at("item_id") == item_id) {
        total += slot.at("quantity").get<std::int64_t>();
      }
    }
    return total;
  }

  // DB にある、アイテムの数の合計と、コイン
  std::int64_t stored_quantity(std::int64_t item_id) {
    return database_.integer(
        "SELECT COALESCE(sum(quantity), 0) FROM inventories WHERE item_id = " +
        std::to_string(item_id) + " AND user_id = " + std::to_string(kUser));
  }
  std::int64_t stored_coins() {
    return database_.integer("SELECT coins FROM wallets WHERE user_id = " +
                             std::to_string(kUser));
  }

  std::int64_t history_count() {
    return get("/v1/users/me/histories?type=synthesis")
        .at("pagination")
        .at("total_count");
  }

  // 新しい順に count 件の、履歴の文
  std::vector<std::string> summaries(std::size_t count) {
    const nlohmann::json page =
        get("/v1/users/me/histories?type=synthesis&page_size=" +
            std::to_string(count));
    std::vector<std::string> summaries;
    summaries.reserve(count);
    for (const auto& row : page.at("data")) {
      summaries.push_back(row.at("summary"));
    }
    return summaries;
  }

  nlohmann::json synthesize(const HttpRequest& request) {
    const HttpResponse response = load_.send(request);
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(Synthesis, SameSeedGivesSameResults) {
  std::vector<std::vector<bool>> results;
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    ASSERT_NO_FATAL_FAILURE(give({.stones = 200, .coins = 100'000}));
    ASSERT_NO_FATAL_FAILURE(reseed(7));
    const std::int64_t histories = history_count();
    std::vector<bool> successes;
    for (std::int64_t sent = 1; sent <= 20; ++sent) {
      SCOPED_TRACE(sent);
      const nlohmann::json body = synthesize(single_request());
      EXPECT_EQ(body.at("recipe_id"), kRecipe);
      EXPECT_EQ(body.at("consumed"),
                nlohmann::json::array(
                    {{{"item_id", kStone}, {"quantity", kStoneCost}}}));
      EXPECT_EQ(body.at("coins"), 100'000 - sent * kCoinsCost);
      const bool success = body.at("success");
      if (success) {
        EXPECT_EQ(body.at("item").at("item_id"), kSword);
        EXPECT_EQ(body.at("item").at("quantity"), 1);
        EXPECT_EQ(body.at("item").at("acquired_at"),
                  "2030-01-01T00:00:00.000Z");
      } else {
        EXPECT_TRUE(body.at("item").is_null());
      }
      EXPECT_EQ(summaries(1), std::vector<std::string>{
                                  success ? "レシピ 1 の合成に成功した"
                                          : "レシピ 1 の合成に失敗した"});
      successes.push_back(success);
    }
    EXPECT_EQ(owned(kStone), 0);
    EXPECT_EQ(coins(), 0);
    EXPECT_EQ(owned(kSword),
              std::count(successes.begin(), successes.end(), true));
    EXPECT_EQ(history_count() - histories, 20);
    results.push_back(successes);
  }
  EXPECT_EQ(results[0], results[1]);

  // まとめて合成しても、同じ順に抽選する
  ASSERT_NO_FATAL_FAILURE(give({.stones = 200, .coins = 100'000}));
  ASSERT_NO_FATAL_FAILURE(reseed(7));
  const nlohmann::json body = synthesize(bulk_request(20));
  const auto success_count =
      std::count(results[0].begin(), results[0].end(), true);
  EXPECT_EQ(body.at("success_count"), success_count);
  EXPECT_EQ(body.at("failure_count"), 20 - success_count);
  EXPECT_EQ(body.at("items").size(), static_cast<std::size_t>(success_count));
  EXPECT_EQ(body.at("consumed"),
            nlohmann::json::array({{{"item_id", kStone}, {"quantity", 200}}}));
  EXPECT_EQ(body.at("coins"), 0);
  EXPECT_EQ(owned(kSword), success_count);
  std::vector<std::string> expected;
  for (auto it = results[0].rbegin(); it != results[0].rend(); ++it) {
    expected.emplace_back(*it ? "レシピ 1 の合成に成功した"
                              : "レシピ 1 の合成に失敗した");
  }
  EXPECT_EQ(summaries(20), expected);
}

// ほかのテストは最新の履歴を読むので、それより前の日時にする。
TEST_F(Synthesis, RecordsTimeOfSynthesis) {
  const auto histories_at_synthesis = [this] {
    return database_.integer(
        "SELECT count(*) FROM histories WHERE type = 'synthesis' AND "
        "created_at = '2029-12-31T03:04:05.678Z' AND user_id = " +
        std::to_string(kUser));
  };
  const std::int64_t before = histories_at_synthesis();
  ASSERT_NO_FATAL_FAILURE(set_clock("2029-12-31T03:04:05.678Z"));
  ASSERT_NO_FATAL_FAILURE(give({.stones = 210, .coins = 105'000}));
  ASSERT_NO_FATAL_FAILURE(reseed(7));
  synthesize(single_request());
  EXPECT_EQ(histories_at_synthesis(), before + 1);
  const nlohmann::json body = synthesize(bulk_request(20));
  EXPECT_EQ(histories_at_synthesis(), before + 21);
  EXPECT_FALSE(body.at("items").empty());
  for (const auto& item : body.at("items")) {
    EXPECT_EQ(item.at("acquired_at"), "2029-12-31T03:04:05.678Z") << item;
  }
}

TEST_F(Synthesis, ChangesNothingWhenShort) {
  const std::int64_t histories = history_count();
  // 2 回分はあるが、3 回分には 1 つ足りない
  ASSERT_NO_FATAL_FAILURE(give({.stones = 29, .coins = 100'000}));
  EXPECT_TRUE(
      is_error(load_.send(bulk_request(3)), 422, "insufficient_materials"));
  EXPECT_EQ(owned(kStone), 29);
  EXPECT_EQ(coins(), 100'000);

  ASSERT_NO_FATAL_FAILURE(give({.stones = 30, .coins = 3 * kCoinsCost - 1}));
  EXPECT_TRUE(is_error(load_.send(bulk_request(3)), 422, "insufficient_coins"));
  EXPECT_EQ(owned(kStone), 30);
  EXPECT_EQ(coins(), 3 * kCoinsCost - 1);

  // 両方足りなければ、素材のほうを返す
  ASSERT_NO_FATAL_FAILURE(give({.stones = 9, .coins = 0}));
  EXPECT_TRUE(
      is_error(load_.send(single_request()), 422, "insufficient_materials"));
  EXPECT_EQ(history_count(), histories);
}

TEST_F(Synthesis, RejectsInvalidRequest) {
  for (HttpRequest request : {single_request(), bulk_request(1)}) {
    SCOPED_TRACE(request.path);
    request.headers.erase("Authorization");
    const HttpResponse response = load_.send(request);
    EXPECT_TRUE(is_error(response, 401, "unauthorized"));
    EXPECT_EQ(response.header("www-authenticate"), "Bearer");
  }
  for (const HttpRequest& request :
       {single_request(0), request_of(kSingle, nlohmann::json::object()),
        bulk_request(0), bulk_request(21),
        request_of(kBulk, {{"recipe_id", 0}, {"count", 1}}),
        request_of(kBulk, {{"recipe_id", 1}})}) {
    SCOPED_TRACE(request.path + " " + request.body);
    EXPECT_TRUE(is_error(load_.send(request), 400, "invalid_parameter"));
  }
  for (const HttpRequest& request :
       {single_request(999'999),
        request_of(kBulk, {{"recipe_id", 999'999}, {"count", 1}})}) {
    SCOPED_TRACE(request.path);
    EXPECT_TRUE(is_error(load_.send(request), 404, "recipe_not_found"));
  }
}

TEST_F(Synthesis, DoesNotOverspendWhenSentTogether) {
  constexpr int kSenders = 20;
  constexpr int kAccepted = 7;
  constexpr std::int64_t kCount = 2;
  // 7 件分と、1 回分の素材。コインは余らせる
  constexpr std::int64_t kStones = kAccepted * kCount * kStoneCost + kStoneCost;
  constexpr std::int64_t kCoins = 1'000'000;
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(give({.stones = kStones, .coins = kCoins}));
    const std::int64_t histories = history_count();
    const auto results =
        send_together(std::vector(kSenders, bulk_request(kCount)));
    EXPECT_EQ(
        count_outcomes(results),
        OutcomeCounts({{"200", kAccepted},
                       {"422 insufficient_materials", kSenders - kAccepted}}));
    std::int64_t swords = 0;
    for (const SendResult& result : results) {
      if (result.response.status == 200) {
        swords +=
            result.response.json().at("success_count").get<std::int64_t>();
      }
    }
    constexpr std::int64_t kStonesLeft =
        kStones - kAccepted * kCount * kStoneCost;
    constexpr std::int64_t kCoinsLeft =
        kCoins - kAccepted * kCount * kCoinsCost;
    EXPECT_EQ(owned(kStone), kStonesLeft);
    EXPECT_EQ(coins(), kCoinsLeft);
    EXPECT_EQ(owned(kSword), swords);
    EXPECT_EQ(stored_quantity(kStone), kStonesLeft);
    EXPECT_EQ(stored_coins(), kCoinsLeft);
    EXPECT_EQ(stored_quantity(kSword), swords);
    EXPECT_EQ(history_count() - histories, kAccepted * kCount);
  }
}

TEST_F(Synthesis, WaitsOnlyFor200And422) {
  ASSERT_NO_FATAL_FAILURE(give({.stones = 30, .coins = 100'000}));
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"POST /v1/synthesis",)"
                R"("min_ms":300,"max_ms":300})")
                .status,
            200);
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"POST /v1/synthesis/bulk",)"
                R"("min_ms":0,"max_ms":0,"per_unit_ms":100})")
                .status,
            200);
  const auto elapsed = [this](const HttpRequest& request, int status) {
    const auto start = SteadyClock::now();
    EXPECT_EQ(load_.send(request).status, status);
    return SteadyClock::now() - start;
  };
  EXPECT_GE(elapsed(single_request(), 200), 300ms);
  const auto two = elapsed(bulk_request(2), 200);
  EXPECT_GE(two, 200ms);
  EXPECT_LT(two, 2000ms);
  // 素材が尽きても、同じように待つ
  EXPECT_GE(elapsed(single_request(), 422), 300ms);
  EXPECT_GE(elapsed(bulk_request(20), 422), 2000ms);

  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"POST /v1/synthesis",)"
                R"("min_ms":3000,"max_ms":3000})")
                .status,
            200);
  EXPECT_LT(elapsed(single_request(0), 400), 2000ms);
  EXPECT_LT(elapsed(single_request(999'999), 404), 2000ms);
}

TEST_F(Synthesis, UsesDefaultDelay) {
  ASSERT_NO_FATAL_FAILURE(give({.stones = 210, .coins = 1'000'000}));
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  auto start = SteadyClock::now();
  synthesize(single_request());
  EXPECT_GE(SteadyClock::now() - start, 50ms);
  start = SteadyClock::now();
  synthesize(bulk_request(20));
  EXPECT_GE(SteadyClock::now() - start, 600ms);
}

TEST_F(Synthesis, DatabaseFaultChangesNothing) {
  ASSERT_NO_FATAL_FAILURE(give({.stones = 20, .coins = 100'000}));
  const std::int64_t histories = history_count();
  for (const auto& [valid, invalid] :
       {std::pair(single_request(), single_request(0)),
        std::pair(bulk_request(1), bulk_request(0))}) {
    SCOPED_TRACE(valid.path);
    ASSERT_EQ(
        put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
            .status,
        200);
    // 400 と 404 では、障害を引かない
    EXPECT_TRUE(is_error(load_.send(invalid), 400, "invalid_parameter"));
    EXPECT_TRUE(
        is_error(load_.send(single_request(999'999)), 404, "recipe_not_found"));
    EXPECT_TRUE(is_error(load_.send(valid), 500, "internal_error"));
  }
  EXPECT_EQ(owned(kStone), 20);
  EXPECT_EQ(coins(), 100'000);
  EXPECT_EQ(history_count(), histories);
}

}  // namespace
}  // namespace ghost::scenario
