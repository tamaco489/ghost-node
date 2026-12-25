#include "ghost/shop/receipt.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/server/endpoint_injection.hpp"
#include "ghost/shop/receipt_handler.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::shop {
namespace {

using namespace std::chrono_literals;
using std::chrono::milliseconds;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr auto kGuard = 20s;

constexpr sim::Clock::TimePoint kNow =
    std::chrono::sys_days{2026y / 1 / 1} + 1ms;

const std::string kEndpoint = "POST /v1/shop/receipts/verify";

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

// 1 つの SQL だけのトランザクションを確定し、結果を返す。
db::Result run(db::Connection& connection, const std::string& sql,
               const std::vector<db::Value>& params = {}) {
  const auto transaction = connection.begin();
  db::Result result = transaction->execute(sql, params);
  transaction->commit();
  return result;
}

// 商品と、有償ジェムを 5 個持つユーザー 1 と 2 を入れる。
void prepare(db::Connection& connection) {
  run(connection, "TRUNCATE users, wallets, products, receipts");
  run(connection,
      "INSERT INTO products (id, paid_gems) VALUES ('gems_120', 120)");
  run(connection,
      "INSERT INTO users (id, name, level, created_at, "
      "access_token_expires_at, refresh_token_expires_at) "
      "SELECT id, 'a', 1, $1, $2, $2 FROM generate_series(1, 2) AS id",
      {kNow, kNow + 24h});
  run(connection,
      "INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
      "SELECT id, 5, 6, 7 FROM generate_series(1, 2) AS id");
}

// 結果の形。付与できれば増えたあとの有償ジェムの数、できなければ code。
std::string outcome_of(
    const std::variant<wallet::Balance, http::Error>& result) {
  if (const auto* error = std::get_if<http::Error>(&result)) {
    return error->code;
  }
  return std::to_string(std::get<wallet::Balance>(result).paid_gems);
}

class ReceiptDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override { prepare(*connection_); }

  std::string use(std::int64_t user_id, const Receipt& receipt) {
    const auto transaction = connection_->begin();
    const auto result = use_receipt(*transaction, user_id, receipt, clock_);
    transaction->commit();
    return outcome_of(result);
  }

  std::int64_t integer(const std::string& sql) {
    return run(*connection_, sql).rows.at(0).at(0).get<std::int64_t>();
  }

  // pid の接続が、ロックを待ち始めるまで待つ。
  static bool wait_until_blocked(std::int32_t pid) {
    const auto observer = connect();
    const auto deadline = std::chrono::steady_clock::now() + kGuard;
    while (std::chrono::steady_clock::now() < deadline) {
      const db::Result result =
          run(*observer, "SELECT cardinality(pg_blocking_pids($1))", {pid});
      if (result.rows.at(0).at(0).get<std::int32_t>() > 0) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }

  const FixedClock clock_;
  const Receipt receipt_{.store = "apple",
                         .receipt = "gems_120:a",
                         .product_id = "gems_120",
                         .paid_gems = 120};
  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(ReceiptDatabaseTest, GrantsOnceAndRecords) {
  EXPECT_FALSE(find_used(*connection_->begin(), receipt_));
  EXPECT_EQ(use(1, receipt_), "125");
  const auto used = find_used(*connection_->begin(), receipt_);
  if (!used) {
    FAIL() << "使用済みになっていない";
  }
  EXPECT_EQ(used->status, 409);
  EXPECT_EQ(used->code, "receipt_already_used");

  const db::Row row =
      run(*connection_,
          "SELECT store, receipt, user_id, product_id, granted_paid_gems, "
          "verified_at FROM receipts")
          .rows.at(0);
  EXPECT_EQ(row.at(0).get<std::string>(), "apple");
  EXPECT_EQ(row.at(1).get<std::string>(), "gems_120:a");
  EXPECT_EQ(row.at(2).get<std::int64_t>(), 1);
  EXPECT_EQ(row.at(3).get<std::string>(), "gems_120");
  EXPECT_EQ(row.at(4).get<std::int64_t>(), 120);
  EXPECT_TRUE(row.at(5).get<db::Timestamp>() == kNow);

  // ほかのユーザーも使えない
  EXPECT_EQ(use(1, receipt_), "receipt_already_used");
  EXPECT_EQ(use(2, receipt_), "receipt_already_used");
  // ストアが違えば、別のレシート
  Receipt other = receipt_;
  other.store = "google";
  EXPECT_FALSE(find_used(*connection_->begin(), other));
  EXPECT_EQ(use(2, other), "125");
  EXPECT_EQ(integer("SELECT sum(paid_gems)::bigint FROM wallets"), 250);
  EXPECT_EQ(integer("SELECT sum(free_gems + coins)::bigint FROM wallets"), 26);
}

TEST_F(ReceiptDatabaseTest, RejectsMissingUserWithoutRecord) {
  EXPECT_EQ(use(3, receipt_), "unauthorized");
  EXPECT_EQ(integer("SELECT count(*) FROM receipts"), 0);
}

TEST_F(ReceiptDatabaseTest, ClearsRecordsAndKeepsGems) {
  ASSERT_EQ(use(1, receipt_), "125");
  const auto transaction = connection_->begin();
  clear_receipts(*transaction);
  transaction->commit();
  EXPECT_EQ(use(1, receipt_), "245");
}

// 同じレシートを別のユーザーが先に使っている間は、確定か取り消しを待つか
TEST_F(ReceiptDatabaseTest, WaitsForSameReceiptOfOtherUser) {
  for (const bool commits : {true, false}) {
    SCOPED_TRACE(commits);
    prepare(*connection_);
    auto first = connection_->begin();
    ASSERT_EQ(outcome_of(use_receipt(*first, 1, receipt_, clock_)), "125");

    const auto waiting = connect();
    const auto second = waiting->begin();
    const auto pid = second->execute("SELECT pg_backend_pid()", {})
                         .rows.at(0)
                         .at(0)
                         .get<std::int32_t>();
    std::string outcome;
    std::jthread thread([&] {
      try {
        outcome = outcome_of(use_receipt(*second, 2, receipt_, clock_));
        second->commit();
      } catch (const std::exception& error) {
        outcome = error.what();
      }
    });
    EXPECT_TRUE(wait_until_blocked(pid));
    if (commits) {
      first->commit();
    }
    first.reset();
    thread.join();
    EXPECT_EQ(outcome, commits ? "receipt_already_used" : "125");
    EXPECT_EQ(integer("SELECT count(*) FROM receipts"), 1);
    EXPECT_EQ(integer("SELECT sum(paid_gems)::bigint FROM wallets"), 130);
  }
}

// 応答と、そこまでの待ち。
struct Outcome {
  http::Response response;
  std::vector<milliseconds> waits;
};

// 実際には待たずに、処理を最後まで進める。
class ReceiptHandlerDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    prepare(*connection_);
    products_ = std::make_unique<Products>(*connection_);
    handler_ = receipt_handler(*products_, clock_);
  }

  // before_grant は、ストアを待つ代わりに呼ぶ。
  // 本文は JSON なので、トークンと取り違えにくい
  Outcome send(
      // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
      const std::string& body, const std::string& token = "user-1",
      const std::function<void()>& before_grant = [] {}) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {{"Authorization", "Bearer " + token}};
    exchange->request.body = body;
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
        before_grant();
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

  std::int64_t paid_gems() {
    return run(*connection_, "SELECT paid_gems FROM wallets WHERE user_id = 1")
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  const FixedClock clock_;
  sim::Random random_{1};
  sim::Injection injection_{
      random_,
      {{kEndpoint, {.defaults = {.min_delay = 30ms, .max_delay = 30ms}}}},
      {{"store", {.defaults = {.min_delay = 400ms, .max_delay = 400ms}}},
       {std::string(server::kDatabaseTarget), {}}}};
  std::unique_ptr<db::Connection> connection_ = connect();
  std::unique_ptr<Products> products_;
  server::Handler handler_;
};

constexpr auto kBody = R"({"store":"apple","receipt":"gems_120:a"})";

void expect_error(const Outcome& outcome, int status, const std::string& code) {
  EXPECT_EQ(outcome.response.status, status);
  EXPECT_EQ(nlohmann::json::parse(outcome.response.body).at("error").at("code"),
            code);
}

TEST_F(ReceiptHandlerDatabaseTest, WaitsForStoreAndGrants) {
  const Outcome outcome = send(kBody);
  EXPECT_EQ(outcome.response.status, 200);
  EXPECT_EQ(outcome.response.content_type, "application/json");
  EXPECT_EQ(
      nlohmann::json::parse(outcome.response.body),
      nlohmann::json(
          {{"product_id", "gems_120"},
           {"granted_paid_gems", 120},
           {"wallet", {{"paid_gems", 125}, {"free_gems", 6}, {"coins", 7}}}}));
  // ストアとエンドポイントの遅延を 1 回で待ち、次は DB の障害の遅延
  EXPECT_EQ(outcome.waits, (std::vector{milliseconds{430}, milliseconds{0}}));
  EXPECT_EQ(paid_gems(), 125);
}

TEST_F(ReceiptHandlerDatabaseTest, DoesNotCallStoreWhenFailureIsKnown) {
  ASSERT_EQ(send(kBody).response.status, 200);
  ASSERT_NO_FATAL_FAILURE(change_target("store", {.fail_next = 1}));
  ASSERT_NO_FATAL_FAILURE(change_target("database", {.fail_next = 1}));
  struct Case {
    std::string body;
    std::string token;
    int status;
    std::string code;
  };
  for (const auto& [body, token, status, code] :
       {Case{"{}", "user-9", 401, "unauthorized"},
        Case{"{}", "user-1", 400, "invalid_parameter"},
        Case{R"({"store":"apple","receipt":"none:a"})", "user-1", 422,
             "invalid_receipt"},
        Case{kBody, "user-1", 409, "receipt_already_used"}}) {
    SCOPED_TRACE(code);
    const Outcome outcome = send(body, token);
    expect_error(outcome, status, code);
    EXPECT_TRUE(outcome.waits.empty());
  }
  EXPECT_EQ(injection_.fail_next("store"), 1);
  EXPECT_EQ(injection_.fail_next("database"), 1);
}

TEST_F(ReceiptHandlerDatabaseTest, CanSendAgainAfterFailure) {
  ASSERT_NO_FATAL_FAILURE(change_target("store", {.fail_next = 1}));
  const Outcome unavailable = send(kBody);
  expect_error(unavailable, 503, "store_unavailable");
  EXPECT_EQ(unavailable.waits, std::vector{milliseconds{430}});
  EXPECT_EQ(paid_gems(), 5);

  ASSERT_NO_FATAL_FAILURE(change_target(
      "database", {.min_delay = 50ms, .max_delay = 50ms, .fail_next = 1}));
  const Outcome failed = send(kBody);
  expect_error(failed, 500, "internal_error");
  EXPECT_EQ(failed.waits, (std::vector{milliseconds{430}, milliseconds{50}}));
  EXPECT_EQ(paid_gems(), 5);

  EXPECT_EQ(send(kBody).response.status, 200);
  EXPECT_EQ(paid_gems(), 125);
}

// ストアを待つ間に使われたレシートを、二重に付与しないか
TEST_F(ReceiptHandlerDatabaseTest, RejectsReceiptUsedWhileWaiting) {
  const Outcome outcome = send(kBody, "user-1", [this] {
    EXPECT_EQ(send(kBody, "user-1").response.status, 200);
  });
  expect_error(outcome, 409, "receipt_already_used");
  EXPECT_EQ(paid_gems(), 125);
}

}  // namespace
}  // namespace ghost::shop
