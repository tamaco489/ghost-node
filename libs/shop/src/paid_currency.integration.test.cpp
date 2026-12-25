#include "ghost/shop/paid_currency.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/server/endpoint_injection.hpp"
#include "ghost/shop/paid_currency_handler.hpp"
#include "ghost/shop/products.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::shop {
namespace {

using namespace std::chrono_literals;
using std::chrono::milliseconds;

constexpr sim::Clock::TimePoint kNow =
    std::chrono::sys_days{2026y / 1 / 1} + 1ms;

const std::string kEndpoint = "POST /v1/shop/paid-currency/purchases";

constexpr auto kBody = R"({"product_id":"gems_120"})";

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-db で動かす");
  }
  return value;
}

std::unique_ptr<db::Connection> connect() {
  return db::connect({.host = environment("GHOST_TEST_DB_HOST"),
                      .user = environment("GHOST_TEST_DB_USER"),
                      .password = environment("GHOST_TEST_DB_PASSWORD"),
                      .database = environment("GHOST_TEST_SCHEMA_DB_NAME")});
}

// 応答と、そこまでの待ち。
struct Outcome {
  http::Response response;
  std::vector<milliseconds> waits;
};

void expect_error(const Outcome& outcome, int status, const std::string& code) {
  EXPECT_EQ(outcome.response.status, status);
  EXPECT_EQ(nlohmann::json::parse(outcome.response.body).at("error").at("code"),
            code);
}

class PaidCurrencyDatabaseTest : public ::testing::Test {
 protected:
  // 商品と、有償ジェムを 5 個持つユーザー 1 と 2 を入れる。
  void SetUp() override {
    run("TRUNCATE users, wallets, products, paid_currency_purchases, "
        "histories, idempotency_keys");
    run("INSERT INTO products (id, paid_gems) VALUES ('gems_120', 120)");
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "SELECT id, 'a', 1, $1, $2, $2 FROM generate_series(1, 2) AS id",
        {kNow, kNow + 24h});
    run("INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
        "SELECT id, 5, 6, 7 FROM generate_series(1, 2) AS id");
    products_ = std::make_unique<Products>(*connection_);
    handler_ = paid_currency_handler(*products_, clock_);
  }

  // 1 つの SQL だけのトランザクションを確定し、結果を返す。
  db::Result run(const std::string& sql,
                 const std::vector<db::Value>& params = {}) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  std::int64_t integer(const std::string& sql) {
    return run(sql).rows.at(0).at(0).get<std::int64_t>();
  }

  std::int64_t paid_gems(std::int64_t user_id = 1) {
    return run("SELECT paid_gems FROM wallets WHERE user_id = $1", {user_id})
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  // 購入、履歴、冪等性のキーの行数の合計。
  std::int64_t records() {
    return integer(
        "SELECT (SELECT count(*) FROM paid_currency_purchases) + "
        "(SELECT count(*) FROM histories) + "
        "(SELECT count(*) FROM idempotency_keys)");
  }

  // 本文とトークンは、ほとんどの呼び出しで省く
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  static http::Request make_request(const std::string& key,
                                    const std::string& body = kBody,
                                    const std::string& token = "user-1") {
    http::Request request;
    request.method = "POST";
    request.path = "/v1/shop/paid-currency/purchases";
    request.headers = {{"Authorization", "Bearer " + token},
                       {"Idempotency-Key", key}};
    request.body = body;
    return request;
  }

  // 実際には待たずに、処理を最後まで進める。during_payment は、決済代行を待つ
  // 代わりに呼ぶ。
  Outcome send(
      const http::Request& request,
      const std::function<void()>& during_payment = [] {}) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request = request;
    exchange->pattern = request.path;
    exchange->injection =
        std::make_shared<server::EndpointInjection>(injection_, kEndpoint);
    Outcome outcome;
    server::Step step = handler_(exchange);
    while (true) {
      if (auto* response = std::get_if<http::Response>(&step.action)) {
        outcome.response = std::move(*response);
        return outcome;
      }
      if (auto* offload = std::get_if<server::Offload>(&step.action)) {
        const server::Next next = offload->work(*connection_);
        step = next();
        continue;
      }
      auto& wait = std::get<server::Wait>(step.action);
      if (outcome.waits.empty()) {
        during_payment();
      }
      outcome.waits.push_back(
          std::chrono::duration_cast<milliseconds>(wait.delay));
      const server::Next next = std::move(wait.next);
      step = next();
    }
  }

  void change_target(const std::string& target,
                     const sim::TargetChange& change) {
    ASSERT_EQ(injection_.change_target(target, change),
              sim::ChangeResult::kChanged);
  }

  const FixedClock clock_;
  sim::Random random_{1};
  sim::Injection injection_{
      random_,
      {{kEndpoint, {.defaults = {.min_delay = 30ms, .max_delay = 30ms}}}},
      {{"payment",
        {.defaults = {.min_delay = 400ms, .max_delay = 400ms},
         .timeout = 3000ms}},
       {std::string(server::kDatabaseTarget), {}}}};
  std::unique_ptr<db::Connection> connection_ = connect();
  std::unique_ptr<Products> products_;
  server::Handler handler_;
};

TEST_F(PaidCurrencyDatabaseTest, RejectsMissingUserWithoutRecord) {
  const auto transaction = connection_->begin();
  const auto result = grant_purchase(
      *transaction, {.user_id = 3, .product_id = "gems_120", .paid_gems = 120},
      clock_);
  transaction->commit();
  ASSERT_TRUE(std::holds_alternative<http::Error>(result));
  EXPECT_EQ(std::get<http::Error>(result).status, 401);
  EXPECT_EQ(records(), 0);
}

TEST_F(PaidCurrencyDatabaseTest, WaitsForPaymentAndGrantsWithRecords) {
  const Outcome outcome = send(make_request("a"));
  ASSERT_EQ(outcome.response.status, 200) << outcome.response.body;
  // 決済代行とエンドポイントの遅延を 1 回で待ち、次は DB の障害の遅延
  EXPECT_EQ(outcome.waits, (std::vector{milliseconds{430}, milliseconds{0}}));

  const db::Result purchases =
      run("SELECT id, user_id, product_id, granted_paid_gems, purchased_at "
          "FROM paid_currency_purchases");
  ASSERT_EQ(purchases.rows.size(), 1U);
  const db::Row& purchase = purchases.rows.at(0);
  EXPECT_EQ(purchase.at(1).get<std::int64_t>(), 1);
  EXPECT_EQ(purchase.at(2).get<std::string>(), "gems_120");
  EXPECT_EQ(purchase.at(3).get<std::int64_t>(), 120);
  EXPECT_TRUE(purchase.at(4).get<db::Timestamp>() == kNow);
  EXPECT_EQ(
      nlohmann::json::parse(outcome.response.body),
      nlohmann::json(
          {{"purchase_id", purchase.at(0).get<std::int64_t>()},
           {"product_id", "gems_120"},
           {"granted_paid_gems", 120},
           {"wallet", {{"paid_gems", 125}, {"free_gems", 6}, {"coins", 7}}}}));

  const db::Result histories =
      run("SELECT user_id, type, summary, created_at FROM histories");
  ASSERT_EQ(histories.rows.size(), 1U);
  const db::Row& history = histories.rows.at(0);
  EXPECT_EQ(history.at(0).get<std::int64_t>(), 1);
  EXPECT_EQ(history.at(1).get<std::string>(), "paid_currency_purchase");
  EXPECT_EQ(history.at(2).get<std::string>(), "商品 gems_120 を購入した");
  EXPECT_TRUE(history.at(3).get<db::Timestamp>() == kNow);

  EXPECT_EQ(paid_gems(), 125);
  EXPECT_EQ(paid_gems(2), 5);
}

TEST_F(PaidCurrencyDatabaseTest, RollsBackWhenGrantFailsHalfway) {
  // 購入を記録したあと、残高の行がなくて失敗する
  const auto remove_wallet = [this] {
    run("DELETE FROM wallets WHERE user_id = 1");
  };
  EXPECT_THROW(static_cast<void>(send(make_request("a"), remove_wallet)),
               std::exception);
  EXPECT_EQ(records(), 0);
}

TEST_F(PaidCurrencyDatabaseTest, DoesNotCallPaymentWhenResultIsKnown) {
  const Outcome first = send(make_request("used"));
  ASSERT_EQ(first.response.status, 200);
  ASSERT_NO_FATAL_FAILURE(change_target("payment", {.fail_next = 1}));
  ASSERT_NO_FATAL_FAILURE(change_target("database", {.fail_next = 1}));

  const Outcome replayed = send(make_request("used"));
  EXPECT_EQ(replayed.response.status, 200);
  EXPECT_EQ(replayed.response.body, first.response.body);
  EXPECT_TRUE(replayed.waits.empty());

  constexpr auto kUnknown = R"({"product_id":"gems_1"})";
  http::Request without_key = make_request("");
  without_key.headers.pop_back();
  struct Case {
    http::Request request;
    int status;
    std::string code;
  };
  // 冪等性の失敗は、商品の失敗より先に返す
  for (const auto& [request, status, code] :
       {Case{make_request("b", "{}", "user-9"), 401, "unauthorized"},
        Case{without_key, 400, "invalid_parameter"},
        Case{make_request("b", "{}"), 400, "invalid_parameter"},
        Case{make_request("b c", kUnknown), 400, "invalid_parameter"},
        Case{make_request("used", kUnknown), 422, "idempotency_key_mismatch"},
        Case{make_request("b", kUnknown), 404, "product_not_found"}}) {
    SCOPED_TRACE(code + " " + request.body);
    const Outcome outcome = send(request);
    expect_error(outcome, status, code);
    EXPECT_TRUE(outcome.waits.empty());
  }
  EXPECT_EQ(injection_.fail_next("payment"), 1);
  EXPECT_EQ(injection_.fail_next("database"), 1);
  EXPECT_EQ(paid_gems(), 125);
  // 最初の購入の、購入、履歴、キーだけが残る
  EXPECT_EQ(records(), 3);
}

TEST_F(PaidCurrencyDatabaseTest, CanSendAgainWithSameKeyAfterFailure) {
  struct Case {
    std::string target;
    sim::TargetChange change;
    int status;
    std::string code;
    std::vector<milliseconds> waits;
  };
  for (const auto& [target, change, status, code, waits] :
       {Case{
            "payment", {.fail_next = 1}, 502, "payment_gateway_error", {430ms}},
        Case{"database",
             {.min_delay = 50ms, .max_delay = 50ms, .fail_next = 1},
             500,
             "internal_error",
             {430ms, 50ms}},
        // 遅延が 3 秒以上なら、必ず失敗させる回数が残っていてもタイムアウト。
        // エンドポイントの遅延は、3 秒と比べずに足す
        Case{"payment",
             {.min_delay = 3000ms, .max_delay = 3000ms, .fail_next = 1},
             504,
             "payment_gateway_timeout",
             {3030ms}},
        Case{"payment",
             {.min_delay = 0ms, .max_delay = 0ms, .timeout_rate = 1.0},
             504,
             "payment_gateway_timeout",
             {3030ms}}}) {
    SCOPED_TRACE(code);
    SetUp();
    injection_.restore_targets();
    ASSERT_NO_FATAL_FAILURE(change_target(target, change));
    const Outcome failed = send(make_request("a"));
    expect_error(failed, status, code);
    EXPECT_EQ(failed.waits, waits);
    EXPECT_EQ(injection_.fail_next(target), 0);
    EXPECT_EQ(paid_gems(), 5);
    EXPECT_EQ(records(), 0);

    injection_.restore_targets();
    EXPECT_EQ(send(make_request("a")).response.status, 200);
    EXPECT_EQ(paid_gems(), 125);
  }
}

// 決済を待つ間に届いた同じキーの再送は、待たずに断り、先の購入を妨げないか
TEST_F(PaidCurrencyDatabaseTest, RejectsSameKeyDuringPayment) {
  const Outcome outcome = send(make_request("a"), [this] {
    const Outcome second = send(make_request("a"));
    expect_error(second, 409, "idempotency_key_in_use");
    EXPECT_TRUE(second.waits.empty());
    // キーはユーザーごとに分ける
    EXPECT_EQ(send(make_request("a", kBody, "user-2")).response.status, 200);
  });
  EXPECT_EQ(outcome.response.status, 200);
  EXPECT_EQ(paid_gems(), 125);
  EXPECT_EQ(paid_gems(2), 125);
}

}  // namespace
}  // namespace ghost::shop
