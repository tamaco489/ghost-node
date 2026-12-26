#include "ghost/gacha/draw.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/sim/adjustable_clock.hpp"

namespace ghost::gacha {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2026y / 2 / 1};
constexpr sim::Clock::TimePoint kFar = std::chrono::sys_days{2099y / 1 / 1};
constexpr std::int64_t kUser = 9'000'000'000;

const std::string kOne = R"({"count":1})";
const std::string kTen = R"({"count":10})";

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

struct Sending {
  std::string body = kOne;
  std::optional<std::string> key = std::nullopt;
  std::string gacha_id = "1";
};

struct Result {
  http::Response response;
  // 遅延を待つ段階まで進んだか
  bool waited;
};

std::string code_of(const Result& result) {
  if (result.response.status == 200) {
    return "";
  }
  return nlohmann::json::parse(result.response.body)
      .at("error")
      .at("code")
      .get<std::string>();
}

class DrawDatabaseTest : public ::testing::Test {
 protected:
  // kUser に、有償 5000、無償 1000 のジェムを入れる
  void SetUp() override {
    run("TRUNCATE users, wallets, inventories, histories, idempotency_keys",
        {});
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES ($1, 'test', 1, $2, $3, $3)",
        {kUser, kStart, kFar});
    run("INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
        "VALUES ($1, 5000, 1000, 7)",
        {kUser});
    clock_.set_fixed(kNow);
  }

  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  std::int64_t integer(const std::string& sql) {
    return connection_->begin()
        ->execute(sql, {})
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  std::int64_t paid_gems() { return integer("SELECT paid_gems FROM wallets"); }
  std::int64_t free_gems() { return integer("SELECT free_gems FROM wallets"); }
  std::int64_t keys() {
    return integer("SELECT count(*) FROM idempotency_keys");
  }

  void expect_unchanged() {
    EXPECT_EQ(paid_gems(), 5000);
    EXPECT_EQ(free_gems(), 1000);
    EXPECT_EQ(integer("SELECT count(*) FROM inventories"), 0);
    EXPECT_EQ(integer("SELECT count(*) FROM histories"), 0);
  }

  // 応答か、遅延の待ちまで進める。
  server::Step start(const Sending& sending) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->parameters = {{"gacha_id", sending.gacha_id}};
    exchange->request.method = "POST";
    exchange->request.path = "/v1/gacha/" + sending.gacha_id + "/draws";
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(kUser)}};
    if (sending.key) {
      exchange->request.headers.push_back(
          {.name = "Idempotency-Key", .value = *sending.key});
    }
    exchange->request.body = sending.body;
    exchange->pattern = "/v1/gacha/{gacha_id}/draws";
    const server::Step step =
        draw_handler(gachas_, items_, clock_, random_)(exchange);
    return std::get<server::Offload>(step.action).work(*connection_)();
  }

  // start の続きを、最後まで進める。
  Result finish(const server::Step& step) {
    if (const auto* response = std::get_if<http::Response>(&step.action)) {
      return {.response = *response, .waited = false};
    }
    const server::Step next = std::get<server::Wait>(step.action).next();
    const server::Step last =
        std::get<server::Offload>(next.action).work(*connection_)();
    return {.response = std::get<http::Response>(last.action), .waited = true};
  }

  Result send(const Sending& sending) { return finish(start(sending)); }

  const sim::SystemClock system_clock_;
  sim::AdjustableClock clock_{system_clock_};
  sim::Random random_{42};
  std::unique_ptr<db::Connection> connection_ = connect();
  const master::Items items_ = make_items();
  const master::Gachas gachas_ = make_gachas();

 private:
  master::Items make_items() {
    run("TRUNCATE items", {});
    run("INSERT INTO items "
        "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
        "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
        "(1002, '炎の剣', 'weapon', 5, 1, NULL)",
        {});
    return master::Items(*connection_);
  }

  // ガチャ 2 からは、マスターにないアイテムが出る
  master::Gachas make_gachas() {
    run("TRUNCATE gachas, gacha_items", {});
    run("INSERT INTO gachas (id, starts_at, ends_at, price_single, price_ten) "
        "VALUES (1, $1, $2, 300, 3000), (2, $1, $2, 300, 3000)",
        {kStart, kEnd});
    run("INSERT INTO gacha_items (gacha_id, item_id, probability) VALUES "
        "(1, 1002, 3000), (1, 1001, 7000), (2, 9999, 10000)",
        {});
    return master::Gachas(*connection_);
  }
};

TEST_F(DrawDatabaseTest, DrawsItemsDecidedBySeed) {
  const Result result = send({.body = kTen});
  ASSERT_EQ(result.response.status, 200) << result.response.body;
  EXPECT_TRUE(result.waited);
  const auto body = nlohmann::json::parse(result.response.body);
  EXPECT_EQ(body.at("gacha_id"), 1);
  // 無償の 1000 を使い切り、残りの 2000 を有償から使う
  EXPECT_EQ(
      body.at("wallet"),
      nlohmann::json({{"paid_gems", 3000}, {"free_gems", 0}, {"coins", 7}}));
  EXPECT_EQ(paid_gems(), 3000);
  EXPECT_EQ(free_gems(), 0);

  const auto& items = body.at("items");
  ASSERT_EQ(items.size(), 10U);
  // シード 42 の列 draw の初めの 5 つは、6893、1570、8192、2822、3022
  EXPECT_EQ(items.at(0).at("item_id"), 1001);
  EXPECT_EQ(items.at(0).at("rarity"), 3);
  EXPECT_EQ(items.at(1).at("item_id"), 1001);
  EXPECT_EQ(items.at(2).at("item_id"), 1002);
  EXPECT_EQ(items.at(2).at("rarity"), 5);
  EXPECT_EQ(items.at(3).at("item_id"), 1001);
  EXPECT_EQ(items.at(4).at("item_id"), 1001);

  // 応答に書いた枠だけが増えている
  EXPECT_EQ(integer("SELECT count(*) FROM inventories"), 10);
  for (const auto& item : items) {
    SCOPED_TRACE(item.dump());
    // item_id、rarity、item_uid だけを返す
    EXPECT_EQ(item.size(), 3U);
    const auto found = connection_->begin()->execute(
        "SELECT 1 FROM inventories WHERE item_uid = $1 AND item_id = $2 "
        "AND user_id = $3 AND quantity = 1 AND acquired_at = $4",
        {item.at("item_uid").get<std::int64_t>(),
         item.at("item_id").get<std::int64_t>(), kUser, kNow});
    EXPECT_EQ(found.rows.size(), 1U);
  }
  const auto histories = connection_->begin()->execute(
      "SELECT user_id, type, summary, created_at FROM histories", {});
  ASSERT_EQ(histories.rows.size(), 1U);
  const db::Row& history = histories.rows.at(0);
  EXPECT_EQ(history.at(0).get<std::int64_t>(), kUser);
  EXPECT_EQ(history.at(1).get<std::string>(), "gacha");
  EXPECT_EQ(history.at(2).get<std::string>(), "ガチャ 1 を 10 回引いた");
  EXPECT_EQ(history.at(3).get<db::Timestamp>(), db::Timestamp(kNow));
}

TEST_F(DrawDatabaseTest, SingleDrawUsesSinglePrice) {
  const Result result = send({});
  ASSERT_EQ(result.response.status, 200) << result.response.body;
  EXPECT_EQ(nlohmann::json::parse(result.response.body).at("items").size(), 1U);
  EXPECT_EQ(paid_gems(), 5000);
  EXPECT_EQ(free_gems(), 700);
  EXPECT_EQ(keys(), 0);
}

TEST_F(DrawDatabaseTest, RejectsInvalidRequestWithoutWaiting) {
  for (const std::string body : {"{}", R"({"count":0})", R"({"count":2})",
                                 R"({"count":9})", R"({"count":11})"}) {
    SCOPED_TRACE(body);
    const Result result = send({.body = body});
    EXPECT_EQ(result.response.status, 400);
    EXPECT_EQ(code_of(result), "invalid_parameter");
    EXPECT_FALSE(result.waited);
  }
  // ID の誤りは、ガチャがないことより先に返す
  EXPECT_EQ(send({.gacha_id = "0"}).response.status, 400);
  EXPECT_EQ(send({.key = "a b"}).response.status, 400);
  expect_unchanged();
  EXPECT_EQ(keys(), 0);
}

TEST_F(DrawDatabaseTest, RejectsOutsidePeriodWithoutWaiting) {
  const auto expect_not_found = [this](const Sending& sending) {
    const Result result = send(sending);
    EXPECT_EQ(result.response.status, 404);
    EXPECT_EQ(code_of(result), "gacha_not_found");
    EXPECT_FALSE(result.waited);
    // キーの登録も残さない
    EXPECT_EQ(keys(), 0);
  };
  expect_not_found({.key = "k", .gacha_id = "3"});
  clock_.set_fixed(kStart - 1ms);
  expect_not_found({.key = "k"});
  clock_.set_fixed(kEnd);
  expect_not_found({.key = "k"});
  expect_not_found({});
  expect_unchanged();

  clock_.set_fixed(kEnd - 1ms);
  EXPECT_EQ(send({.key = "k"}).response.status, 200);
}

TEST_F(DrawDatabaseTest, ChecksPeriodBeforeDelayAndRecordsTimeAfterLock) {
  const server::Step waiting = start({});
  clock_.set_fixed(kEnd + 1h);
  EXPECT_EQ(finish(waiting).response.status, 200);
  const auto times = connection_->begin()->execute(
      "SELECT i.acquired_at, h.created_at FROM inventories AS i, "
      "histories AS h",
      {});
  ASSERT_EQ(times.rows.size(), 1U);
  EXPECT_EQ(times.rows.at(0).at(0).get<db::Timestamp>(),
            db::Timestamp(kEnd + 1h));
  EXPECT_EQ(times.rows.at(0).at(1).get<db::Timestamp>(),
            db::Timestamp(kEnd + 1h));
}

TEST_F(DrawDatabaseTest, ShortageWaitsAndChangesNothing) {
  run("UPDATE wallets SET paid_gems = 1999", {});
  const Result result = send({.body = kTen, .key = "k"});
  EXPECT_EQ(result.response.status, 422);
  EXPECT_EQ(code_of(result), "insufficient_gems");
  EXPECT_TRUE(result.waited);
  EXPECT_EQ(paid_gems(), 1999);
  EXPECT_EQ(free_gems(), 1000);
  EXPECT_EQ(integer("SELECT count(*) FROM inventories"), 0);
  EXPECT_EQ(integer("SELECT count(*) FROM histories"), 0);

  // キーが消えるので、足してから同じキーで引ける。乱数の列も進んでいない
  run("UPDATE wallets SET paid_gems = 2000", {});
  const Result retried = send({.body = kTen, .key = "k"});
  ASSERT_EQ(retried.response.status, 200) << retried.response.body;
  EXPECT_EQ(paid_gems(), 0);
  EXPECT_EQ(nlohmann::json::parse(retried.response.body)
                .at("items")
                .at(2)
                .at("item_id"),
            1002);
}

TEST_F(DrawDatabaseTest, ReplaysFirstResponseWithoutWaiting) {
  const Result first = send({.body = kTen, .key = "k"});
  ASSERT_EQ(first.response.status, 200) << first.response.body;
  // 24 時間たつ前の再送には、前回の応答を返す
  clock_.set_fixed(kNow + 23h);
  const Result second = send({.body = kTen, .key = "k"});
  EXPECT_EQ(second.response.status, 200);
  EXPECT_EQ(second.response.body, first.response.body);
  EXPECT_FALSE(second.waited);

  const Result other = send({.body = kOne, .key = "k"});
  EXPECT_EQ(other.response.status, 422);
  EXPECT_EQ(code_of(other), "idempotency_key_mismatch");
  EXPECT_FALSE(other.waited);

  EXPECT_EQ(paid_gems(), 3000);
  EXPECT_EQ(integer("SELECT count(*) FROM inventories"), 10);
  EXPECT_EQ(integer("SELECT count(*) FROM histories"), 1);
}

TEST_F(DrawDatabaseTest, ReplaysAfterPeriodEnds) {
  clock_.set_fixed(kEnd - 1ms);
  const Result first = send({.key = "k"});
  ASSERT_EQ(first.response.status, 200) << first.response.body;
  clock_.set_fixed(kEnd);
  EXPECT_EQ(send({.key = "k"}).response.body, first.response.body);
}

TEST_F(DrawDatabaseTest, RejectsSameKeyWhileWaiting) {
  const server::Step waiting = start({.key = "k"});
  const Result second = send({.key = "k"});
  EXPECT_EQ(second.response.status, 409);
  EXPECT_EQ(code_of(second), "idempotency_key_in_use");
  EXPECT_FALSE(second.waited);
  EXPECT_EQ(finish(waiting).response.status, 200);
  EXPECT_EQ(free_gems(), 700);
}

TEST_F(DrawDatabaseTest, FailureKeepsGemsAndReleasesKey) {
  // ジェムを減らしたあとで失敗する
  EXPECT_THROW(send({.key = "k", .gacha_id = "2"}), std::runtime_error);
  EXPECT_THROW(send({.gacha_id = "2"}), std::runtime_error);
  expect_unchanged();
  EXPECT_EQ(keys(), 0);
}

TEST_F(DrawDatabaseTest, UserDeletedWhileWaitingIsUnauthorized) {
  const server::Step waiting = start({.key = "k"});
  run("DELETE FROM users", {});
  const Result result = finish(waiting);
  EXPECT_EQ(result.response.status, 401);
  EXPECT_EQ(code_of(result), "unauthorized");
  expect_unchanged();
  EXPECT_EQ(keys(), 0);
}

}  // namespace
}  // namespace ghost::gacha
