#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <latch>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

const std::string kEndpoint =
    "POST /v1/limited-items/{limited_item_id}/purchases";

constexpr std::int64_t kUser = kPurchaseUsers.first;
constexpr std::int64_t kPoorUser = kUser + 1;
constexpr std::int64_t kUnreservedUser = kUser + 2;
// 先の日時の履歴が残るので、最新の履歴を読むテストのユーザーと分ける
constexpr std::int64_t kPeriodUser = kUser + 3;

// 限定アイテム 1 の価格と、売るアイテム
constexpr std::int64_t kPrice = 3000;
constexpr std::int64_t kItemId = 1100;
// 2 回買っても足りる数。二重に買えば、残高の合計で分かる
constexpr std::int64_t kInitialGems = 2 * kPrice + 1;

HttpRequest post_request(std::int64_t user_id, const std::string& path) {
  return {
      .method = "POST",
      .path = path,
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}}};
}

HttpRequest purchase_request(std::int64_t user_id,
                             const std::string& limited_item = "1") {
  return post_request(user_id,
                      "/v1/limited-items/" + limited_item + "/purchases");
}

HttpRequest with_key(HttpRequest purchase, const std::string& key) {
  purchase.headers.emplace("Idempotency-Key", key);
  return purchase;
}

// 200、または 409 not_reserved の形。
std::string outcome_of(const HttpResponse& response) {
  std::string status = std::to_string(response.status);
  if (response.status == 200) {
    return status;
  }
  return status + " " +
         response.json().at("error").at("code").get<std::string>();
}

// requests を、別の接続で同時に送り、送った順の結果を返す。
std::vector<std::string> send_together(
    const std::vector<HttpRequest>& requests) {
  std::vector<std::string> outcomes(requests.size());
  std::latch ready(static_cast<std::ptrdiff_t>(requests.size()));
  {
    std::vector<std::jthread> threads;
    threads.reserve(requests.size());
    try {
      for (std::size_t i = 0; i < requests.size(); ++i) {
        threads.emplace_back([&, i] {
          ready.arrive_and_wait();
          try {
            outcomes[i] = outcome_of(load_client().send(requests[i]));
          } catch (const std::exception& error) {
            outcomes[i] = error.what();
          }
        });
      }
    } catch (...) {
      // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
      ready.count_down(
          static_cast<std::ptrdiff_t>(requests.size() - threads.size()));
      throw;
    }
  }
  return outcomes;
}

std::string between(const UserRange& users) {
  return "BETWEEN " + std::to_string(users.first) + " AND " +
         std::to_string(users.last);
}

class PurchaseScenario : public ScenarioTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    prepare_user(kUser, {{"paid_gems", kInitialGems}});
    prepare_user(kPoorUser, {{"paid_gems", kPrice - 1}});
    prepare_user(kUnreservedUser, {{"paid_gems", kInitialGems}});
  }

  // 通貨を揃え、所持品を空にする。
  void prepare_user(std::int64_t user_id, const nlohmann::json& wallet) {
    const HttpResponse response =
        put(admin_, "/admin/users/" + std::to_string(user_id),
            nlohmann::json({{"access_token_expires_at", "2099-12-31T23:59:59Z"},
                            {"wallet", wallet},
                            {"inventory", nlohmann::json::array()}})
                .dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  void set_clock(const std::string& now) {
    ASSERT_EQ(put(admin_, "/admin/clock",
                  nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump())
                  .status,
              200);
  }

  void reserve(std::int64_t user_id) {
    const HttpResponse response =
        load_.send(post_request(user_id, "/v1/limited-items/1/reservations"));
    ASSERT_EQ(response.status, 201) << response.body;
  }

  nlohmann::json get(std::int64_t user_id, const std::string& path) {
    HttpRequest read = post_request(user_id, path);
    read.method = "GET";
    const HttpResponse response = load_.send(read);
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  int put_latency(int min_ms, int max_ms) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", kEndpoint},
                               {"min_ms", min_ms},
                               {"max_ms", max_ms}})
                   .dump())
        .status;
  }

  std::int64_t sold_count() {
    return database_.integer(
        "SELECT sold_count FROM limited_item_stocks "
        "WHERE limited_item_id = 1");
  }

  std::int64_t paid_gems(const UserRange& users) {
    return database_.integer(
        "SELECT sum(paid_gems) FROM wallets WHERE user_id " + between(users));
  }

  std::int64_t histories(const UserRange& users) {
    return database_.integer(
        "SELECT count(*) FROM histories WHERE type = 'limited_item_purchase' "
        "AND user_id " +
        between(users));
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(PurchaseScenario, BuysReservedItem) {
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-02T03:04:05.678Z"})")
                .status,
            200);
  const nlohmann::json before = get(kUser, "/v1/users/me/wallet");
  ASSERT_NO_FATAL_FAILURE(reserve(kUser));
  const HttpResponse purchased = load_.send(purchase_request(kUser));
  ASSERT_EQ(purchased.status, 200) << purchased.body;
  EXPECT_EQ(purchased.header("content-type"), "application/json");

  const nlohmann::json slots = get(kUser, "/v1/users/me/inventory").at("data");
  ASSERT_EQ(slots.size(), 1U) << slots;
  EXPECT_EQ(slots.at(0).at("item_id"), kItemId);
  EXPECT_EQ(slots.at(0).at("acquired_at"), "2030-01-02T03:04:05.678Z");
  const nlohmann::json wallet = get(kUser, "/v1/users/me/wallet");
  EXPECT_EQ(wallet, nlohmann::json({{"paid_gems", kInitialGems - kPrice},
                                    {"free_gems", before.at("free_gems")},
                                    {"coins", before.at("coins")}}));
  EXPECT_EQ(purchased.json(), nlohmann::json({{"limited_item_id", 1},
                                              {"item", slots.at(0)},
                                              {"wallet", wallet}}));

  const nlohmann::json item = get(kUser, "/v1/limited-items/1");
  EXPECT_EQ(item.at("my_status"), "purchased");
  EXPECT_EQ(item.at("sold_count"), 1);
  EXPECT_EQ(item.at("reserved_count"), 1);
  EXPECT_EQ(
      database_.integer("SELECT count(*) FROM limited_item_reservations WHERE "
                        "purchased_at = '2030-01-02T03:04:05.678Z' AND "
                        "limited_item_id = 1 AND user_id = " +
                        std::to_string(kUser)),
      1);
  const nlohmann::json history =
      get(kUser, "/v1/users/me/histories?page_size=1").at("data").at(0);
  EXPECT_EQ(history.at("type"), "limited_item_purchase");
  EXPECT_EQ(history.at("summary"), "限定アイテム 1 を購入した");
  EXPECT_EQ(history.at("created_at"), "2030-01-02T03:04:05.678Z");

  EXPECT_TRUE(
      is_error(load_.send(purchase_request(kUser)), 409, "already_purchased"));
}

TEST_F(PurchaseScenario, RejectsInvalidRequest) {
  HttpRequest without_token = purchase_request(kUser, "0");
  without_token.headers.clear();
  const HttpResponse unauthorized = load_.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(is_error(load_.send(purchase_request(kUser, "0")), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(is_error(
      load_.send(with_key(purchase_request(kUser), std::string(65, 'a'))), 400,
      "invalid_parameter"));
  EXPECT_TRUE(is_error(load_.send(purchase_request(kUser, "99999")), 404,
                       "limited_item_not_found"));
  // 3 は販売の前、4 は販売の後
  EXPECT_TRUE(
      is_error(load_.send(purchase_request(kUser, "3")), 409, "not_on_sale"));
  EXPECT_TRUE(
      is_error(load_.send(purchase_request(kUser, "4")), 409, "not_on_sale"));
  EXPECT_TRUE(
      is_error(load_.send(purchase_request(kUser)), 409, "not_reserved"));
  ASSERT_NO_FATAL_FAILURE(reserve(kPoorUser));
  EXPECT_TRUE(is_error(load_.send(purchase_request(kPoorUser)), 422,
                       "insufficient_gems"));
  EXPECT_EQ(sold_count(), 0);
}

// 期間は db/master/limited_items.csv の値。3 は 2099 年に始まり、4 は 2000
// 年に終わる。
TEST_F(PurchaseScenario, SellsOnlyFromStartUntilEnd) {
  ASSERT_NO_FATAL_FAILURE(
      prepare_user(kPeriodUser, {{"paid_gems", kInitialGems}}));
  const auto reserve_item = [this](const std::string& id) {
    return load_
        .send(post_request(kPeriodUser,
                           "/v1/limited-items/" + id + "/reservations"))
        .status;
  };
  ASSERT_NO_FATAL_FAILURE(set_clock("2098-12-31T23:59:59Z"));
  EXPECT_TRUE(is_error(load_.send(purchase_request(kPeriodUser, "3")), 409,
                       "not_on_sale"));
  ASSERT_NO_FATAL_FAILURE(set_clock("2099-01-01T00:00:00Z"));
  ASSERT_EQ(reserve_item("3"), 201);
  EXPECT_EQ(load_.send(purchase_request(kPeriodUser, "3")).status, 200);

  ASSERT_NO_FATAL_FAILURE(set_clock("2000-12-31T23:59:58Z"));
  ASSERT_EQ(reserve_item("4"), 201);
  EXPECT_EQ(load_.send(purchase_request(kPeriodUser, "4")).status, 200);
  // 期間は、購入済みかどうかより先に確かめる
  ASSERT_NO_FATAL_FAILURE(set_clock("2000-12-31T23:59:59Z"));
  EXPECT_TRUE(is_error(load_.send(purchase_request(kPeriodUser, "4")), 409,
                       "not_on_sale"));
}

TEST_F(PurchaseScenario, LimitsDelay) {
  EXPECT_EQ(put_latency(0, 201), 400);
  EXPECT_EQ(put_latency(0, 200), 200);
}

TEST_F(PurchaseScenario, WaitsByDefault) {
  ASSERT_NO_FATAL_FAILURE(reserve(kUser));
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_.send(purchase_request(kUser)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 20ms);
}

TEST_F(PurchaseScenario, WaitsInLockEvenWhenRejected) {
  ASSERT_NO_FATAL_FAILURE(reserve(kUser));
  ASSERT_NO_FATAL_FAILURE(reserve(kPoorUser));
  ASSERT_EQ(load_.send(purchase_request(kUser)).status, 200);
  ASSERT_EQ(put_latency(100, 100), 200);
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる。
  // キーの有無で通る処理が違うので、両方を混ぜる
  const auto start = SteadyClock::now();
  EXPECT_EQ(
      send_together({purchase_request(kUser),
                     with_key(purchase_request(kPoorUser), "a"),
                     with_key(purchase_request(kUnreservedUser), "b")}),
      (std::vector<std::string>{"409 already_purchased",
                                "422 insufficient_gems", "409 not_reserved"}));
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(PurchaseScenario, SellsOnceToEachConcurrentUser) {
  constexpr int kBuyers = 100;
  constexpr UserRange kUsers{.first = kConcurrentUsers.first,
                             .last = kConcurrentUsers.first + kBuyers - 1};
  // 同じ人の 2 件が並ぶ順に送る
  std::vector<HttpRequest> requests;
  requests.reserve(2 * std::size_t{kBuyers});
  for (std::int64_t user_id = kUsers.first; user_id <= kUsers.last; ++user_id) {
    ASSERT_NO_FATAL_FAILURE(
        prepare_user(user_id, {{"paid_gems", kInitialGems}}));
    ASSERT_NO_FATAL_FAILURE(reserve(user_id));
    requests.insert(requests.end(), 2, purchase_request(user_id));
  }
  ASSERT_EQ(put_latency(1, 2), 200);
  const std::int64_t sold_before = sold_count();
  const std::int64_t gems_before = paid_gems(kUsers);
  const std::int64_t histories_before = histories(kUsers);

  const std::vector<std::string> outcomes = send_together(requests);
  std::map<std::string, int> counts;
  for (const std::string& outcome : outcomes) {
    ++counts[outcome];
  }
  EXPECT_EQ(counts, (std::map<std::string, int>{
                        {"200", kBuyers}, {"409 already_purchased", kBuyers}}));
  EXPECT_EQ(sold_count() - sold_before, kBuyers);
  EXPECT_EQ(gems_before - paid_gems(kUsers), kBuyers * kPrice);
  EXPECT_EQ(histories(kUsers) - histories_before, kBuyers);
  // 始めに所持品を空にしたので、枠の数が、増えた数になる
  EXPECT_EQ(
      database_.integer("SELECT count(*) FROM inventories WHERE user_id " +
                        between(kUsers)),
      kBuyers);
  EXPECT_EQ(database_.integer("SELECT count(DISTINCT user_id) FROM inventories "
                              "WHERE user_id " +
                              between(kUsers)),
            kBuyers);
}

// 在庫の行のロックを持ったまま送り、再送が、ロックを待たないことも確かめる
TEST_F(PurchaseScenario, ReplaysResponseWithoutWaitingForLock) {
  ASSERT_NO_FATAL_FAILURE(reserve(kUser));
  const HttpRequest purchase = with_key(purchase_request(kUser), "key-1");
  const HttpResponse first = load_.send(purchase);
  ASSERT_EQ(first.status, 200) << first.body;

  Database holder;
  holder.execute("BEGIN");
  holder.execute("SELECT 1 FROM limited_item_stocks FOR UPDATE");
  const HttpResponse again = load_.send(purchase);
  EXPECT_EQ(again.status, 200);
  EXPECT_EQ(again.body, first.body);
  EXPECT_TRUE(
      is_error(load_.send(with_key(purchase_request(kUser, "2"), "key-1")), 422,
               "idempotency_key_mismatch"));
  holder.execute("ROLLBACK");

  EXPECT_EQ(sold_count(), 1);
  EXPECT_EQ(paid_gems({.first = kUser, .last = kUser}), kInitialGems - kPrice);
}

// 24 時間が過ぎると前回の応答を返さず、購入済みとして断る。
TEST_F(PurchaseScenario, ForgetsKeyAfter24Hours) {
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-01T00:00:00Z"));
  ASSERT_NO_FATAL_FAILURE(reserve(kUser));
  const HttpRequest purchase = with_key(purchase_request(kUser), "day");
  const HttpResponse first = load_.send(purchase);
  ASSERT_EQ(first.status, 200) << first.body;
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-01T23:59:59Z"));
  EXPECT_EQ(load_.send(purchase).body, first.body);
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-02T00:00:00Z"));
  EXPECT_TRUE(is_error(load_.send(purchase), 409, "already_purchased"));
}

TEST_F(PurchaseScenario, BuysOnceForConcurrentRequestsWithSameKey) {
  ASSERT_NO_FATAL_FAILURE(reserve(kUser));
  ASSERT_EQ(put_latency(20, 20), 200);
  const std::vector<std::string> outcomes = send_together(
      std::vector<HttpRequest>(10, with_key(purchase_request(kUser), "key-1")));
  const auto succeeded = std::ranges::count(outcomes, std::string("200"));
  EXPECT_GE(succeeded, 1);
  // 確定したあとに届いたものは、前回の応答を返す
  EXPECT_EQ(
      succeeded + std::ranges::count(outcomes,
                                     std::string("409 idempotency_key_in_use")),
      std::ssize(outcomes))
      << nlohmann::json(outcomes).dump();
  EXPECT_EQ(sold_count(), 1);
  EXPECT_EQ(paid_gems({.first = kUser, .last = kUser}), kInitialGems - kPrice);
}

TEST_F(PurchaseScenario, AcceptsSameKeyAfterRejection) {
  ASSERT_NO_FATAL_FAILURE(reserve(kPoorUser));
  const HttpRequest purchase = with_key(purchase_request(kPoorUser), "key-1");
  EXPECT_TRUE(is_error(load_.send(purchase), 422, "insufficient_gems"));
  ASSERT_NO_FATAL_FAILURE(prepare_user(kPoorUser, {{"paid_gems", kPrice}}));
  EXPECT_EQ(load_.send(purchase).status, 200);
  EXPECT_EQ(paid_gems({.first = kPoorUser, .last = kPoorUser}), 0);
}

}  // namespace
}  // namespace ghost::scenario
