#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/metrics.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

constexpr std::int64_t kUser = kPaidCurrencyUsers.first;

constexpr auto kPaymentErrors =
    R"(ghost_node_fault_injections_total{target="payment",kind="error"})";
constexpr auto kPaymentTimeouts =
    R"(ghost_node_fault_injections_total{target="payment",kind="timeout"})";

HttpRequest get_request(const std::string& path) {
  return {
      .path = path,
      .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)}}};
}

HttpRequest purchase_request(const std::string& key,
                             const std::string& product_id = "gems_1200") {
  return {.method = "POST",
          .path = "/v1/shop/paid-currency/purchases",
          .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)},
                      {"Idempotency-Key", key},
                      {"Content-Type", "application/json"}},
          .body = nlohmann::json({{"product_id", product_id}}).dump()};
}

class PaidCurrency : public ScenarioTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    reset_wallet();
  }

  void reset_wallet() {
    const HttpResponse response =
        put(admin_, "/admin/users/" + std::to_string(kUser),
            R"({"wallet":{"paid_gems":5,"free_gems":6,"coins":7}})");
    ASSERT_EQ(response.status, 200) << response.body;
  }

  void set_clock(const std::string& now) {
    ASSERT_EQ(put(admin_, "/admin/clock",
                  nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump())
                  .status,
              200);
  }

  void change_target(const std::string& target, nlohmann::json fields) {
    fields["target"] = target;
    const HttpResponse response = put(admin_, "/admin/faults", fields.dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  std::int64_t paid_gems() {
    return load_.send(get_request("/v1/users/me/wallet"))
        .json()
        .at("paid_gems");
  }

  // DB にある、購入の記録の数。初期化では消えない
  std::int64_t purchases() {
    return database_.integer(
        "SELECT count(*) FROM paid_currency_purchases WHERE user_id = " +
        std::to_string(kUser));
  }

  // 応答を捨てられた購入が、最後まで進んだか。
  bool wait_until_completed(const std::string& key) {
    const auto deadline = SteadyClock::now() + 20s;
    while (SteadyClock::now() < deadline) {
      if (database_.integer("SELECT count(*) FROM idempotency_keys "
                            "WHERE status = 'completed' AND key = '" +
                            key + "' AND user_id = " + std::to_string(kUser)) ==
          1) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(PaidCurrency, GrantsAndReplaysSameKey) {
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-02T03:04:05.678Z"})")
                .status,
            200);
  const HttpResponse response = load_.send(purchase_request("a"));
  ASSERT_EQ(response.status, 200) << response.body;
  EXPECT_EQ(response.header("content-type"), "application/json");
  nlohmann::json body = response.json();
  EXPECT_GT(body.at("purchase_id").get<std::int64_t>(), 0);
  EXPECT_EQ(
      database_.integer("SELECT count(*) FROM paid_currency_purchases WHERE "
                        "purchased_at = '2030-01-02T03:04:05.678Z' AND id = " +
                        body.at("purchase_id").dump()),
      1);
  body.erase("purchase_id");
  EXPECT_EQ(
      body,
      nlohmann::json(
          {{"product_id", "gems_1200"},
           {"granted_paid_gems", 1200},
           {"wallet", {{"paid_gems", 1205}, {"free_gems", 6}, {"coins", 7}}}}));

  const nlohmann::json histories =
      load_.send(get_request("/v1/users/me/histories?page_size=1")).json();
  ASSERT_EQ(histories.at("data").size(), 1U);
  const nlohmann::json& history = histories.at("data")[0];
  EXPECT_EQ(history.at("type"), "paid_currency_purchase");
  EXPECT_EQ(history.at("summary"), "商品 gems_1200 を購入した");
  EXPECT_EQ(history.at("created_at"), "2030-01-02T03:04:05.678Z");

  const HttpResponse replayed = load_.send(purchase_request("a"));
  EXPECT_EQ(replayed.status, 200);
  EXPECT_EQ(replayed.body, response.body);
  EXPECT_TRUE(is_error(load_.send(purchase_request("a", "gems_120")), 422,
                       "idempotency_key_mismatch"));
  EXPECT_EQ(paid_gems(), 1205);

  EXPECT_EQ(load_.send(purchase_request("b")).status, 200);
  EXPECT_EQ(paid_gems(), 2405);
}

TEST_F(PaidCurrency, GrantsAgainWithSameKeyAfter24Hours) {
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-01T00:00:00Z"));
  const HttpResponse first = load_.send(purchase_request("day"));
  ASSERT_EQ(first.status, 200) << first.body;
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-01T23:59:59Z"));
  EXPECT_EQ(load_.send(purchase_request("day")).body, first.body);
  EXPECT_EQ(paid_gems(), 1205);
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-02T00:00:00Z"));
  EXPECT_EQ(load_.send(purchase_request("day")).status, 200);
  EXPECT_EQ(paid_gems(), 2405);
}

TEST_F(PaidCurrency, RejectsInvalidRequest) {
  HttpRequest without_token = purchase_request("a");
  without_token.headers.erase("Authorization");
  const HttpResponse unauthorized = load_.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");

  HttpRequest without_key = purchase_request("a");
  without_key.headers.erase("Idempotency-Key");
  HttpRequest without_product = purchase_request("a");
  without_product.body = "{}";
  for (const HttpRequest& request :
       {without_key, without_product, purchase_request("a b")}) {
    EXPECT_TRUE(is_error(load_.send(request), 400, "invalid_parameter"));
  }
  EXPECT_TRUE(is_error(load_.send(purchase_request("a", "gems_1")), 404,
                       "product_not_found"));
  EXPECT_EQ(paid_gems(), 5);
  // 失敗したリクエストは、キーを残さない
  EXPECT_EQ(load_.send(purchase_request("a")).status, 200);
}

TEST_F(PaidCurrency, PaymentFailureIsCountedAndCanBeSentAgain) {
  ASSERT_NO_FATAL_FAILURE(change_target(
      "payment",
      {{"latency_ms", {{"min", 200}, {"max", 200}}}, {"fail_next", 1}}));
  const auto before = MetricsSnapshot(admin_).value(kPaymentErrors);
  const auto start = SteadyClock::now();
  EXPECT_TRUE(is_error(load_.send(purchase_request("a")), 502,
                       "payment_gateway_error"));
  EXPECT_GE(SteadyClock::now() - start, 200ms);
  EXPECT_EQ(paid_gems(), 5);
  EXPECT_EQ(load_.send(purchase_request("a")).status, 200);
  EXPECT_EQ(paid_gems(), 1205);
  EXPECT_EQ(MetricsSnapshot(admin_).value(kPaymentErrors) - before, 1);
}

TEST_F(PaidCurrency, TimesOutAfterThreeSeconds) {
  // 選ばれた遅延を待つと、クライアントの 10 秒の上限を超える
  ASSERT_NO_FATAL_FAILURE(change_target(
      "payment",
      {{"latency_ms", {{"min", 60000}, {"max", 60000}}}, {"fail_next", 1}}));
  const MetricsSnapshot before(admin_);
  const auto start = SteadyClock::now();
  EXPECT_TRUE(is_error(load_.send(purchase_request("a")), 504,
                       "payment_gateway_timeout"));
  EXPECT_GE(SteadyClock::now() - start, 3s);
  EXPECT_EQ(paid_gems(), 5);
  const MetricsSnapshot after(admin_);
  EXPECT_EQ(after.value(kPaymentTimeouts) - before.value(kPaymentTimeouts), 1);
  EXPECT_EQ(after.value(kPaymentErrors), before.value(kPaymentErrors));

  // fail_next も減ったので、遅延だけを戻せば成功する
  ASSERT_NO_FATAL_FAILURE(
      change_target("payment", {{"latency_ms", {{"min", 0}, {"max", 0}}}}));
  EXPECT_EQ(load_.send(purchase_request("a")).status, 200);
  EXPECT_EQ(paid_gems(), 1205);
}

TEST_F(PaidCurrency, FinishesAfterClientDisconnects) {
  ASSERT_NO_FATAL_FAILURE(change_target(
      "payment", {{"latency_ms", {{"min", 2000}, {"max", 2000}}}}));
  HttpRequest request = purchase_request("a");
  request.timeout = 1000ms;
  EXPECT_THROW(load_client().send(request), TransportError);
  ASSERT_TRUE(wait_until_completed("a"));
  EXPECT_EQ(paid_gems(), 1205);

  // もう一度決済すると失敗する
  ASSERT_NO_FATAL_FAILURE(change_target("payment", {{"fail_next", 1}}));
  EXPECT_EQ(load_.send(purchase_request("a")).status, 200);
  EXPECT_EQ(paid_gems(), 1205);
}

TEST_F(PaidCurrency, CanBeSentAgainAfterGrantFails) {
  ASSERT_NO_FATAL_FAILURE(change_target("database", {{"fail_next", 1}}));
  EXPECT_TRUE(
      is_error(load_.send(purchase_request("a")), 500, "internal_error"));
  EXPECT_EQ(paid_gems(), 5);
  EXPECT_EQ(load_.send(purchase_request("a")).status, 200);
  EXPECT_EQ(paid_gems(), 1205);
}

TEST_F(PaidCurrency, GrantsOnceWhenSentTogether) {
  // どのリクエストも、最初の購入が終わる前に届く長さにする。終わったあとに
  // 届くと、保存した応答の 200 が返り、下の件数が合わない
  ASSERT_NO_FATAL_FAILURE(change_target(
      "payment", {{"latency_ms", {{"min", 500}, {"max", 500}}}}));
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"idempotency"}));
    ASSERT_NO_FATAL_FAILURE(reset_wallet());
    const std::int64_t purchases_before = purchases();
    EXPECT_EQ(count_outcomes(
                  send_together(std::vector(10, purchase_request("same")))),
              OutcomeCounts({{"200", 1}, {"409 idempotency_key_in_use", 9}}));
    EXPECT_EQ(paid_gems(), 1205);
    EXPECT_EQ(
        database_.integer("SELECT paid_gems FROM wallets WHERE user_id = " +
                          std::to_string(kUser)),
        1205);
    EXPECT_EQ(purchases() - purchases_before, 1);
  }
}

TEST_F(PaidCurrency, WaitsForPaymentByDefault) {
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["faults"]})"})
                .status,
            204);
  // 既定では、失敗とタイムアウトも起きる。どの結果でも 200 ミリ秒は待つ
  const auto start = SteadyClock::now();
  const int status = load_.send(purchase_request("a")).status;
  EXPECT_GE(SteadyClock::now() - start, 200ms);
  EXPECT_TRUE(status == 200 || status == 502 || status == 504) << status;
}

}  // namespace
}  // namespace ghost::scenario
