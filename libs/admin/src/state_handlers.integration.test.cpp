#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

#include "ghost/admin/limited_item_handler.hpp"
#include "ghost/admin/reset_handler.hpp"
#include "ghost/admin/token_list_handler.hpp"
#include "ghost/admin/user_handler.hpp"
#include "test_items.hpp"
#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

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

// 送るたびに、処理が終わってから次の処理を同じ接続で始める。
// そのため、確定し忘れた変更は、次に読むと消えている。
class StateHandlersDatabaseTest : public ::testing::Test {
 protected:
  // 予約が 2 つある限定アイテム 1 と、ユーザー 1 と 2 を入れる
  void SetUp() override {
    run("TRUNCATE users, wallets, staminas, inventories, limited_items, "
        "limited_item_stocks, limited_item_reservations, friend_requests, "
        "receipts, idempotency_keys, presents, login_bonuses, quest_progress",
        {});
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES (1, 'a', 1, $1, $1, $2), (2, 'b', 1, $1, $1, $2)",
        {kStart, kEnd});
    run("INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
        "VALUES (1, 1, 2, 3), (2, 4, 5, 6)",
        {});
    run("INSERT INTO staminas (user_id, current, updated_at) "
        "VALUES (1, 7, $1), (2, 8, $1)",
        {kStart});
    run("INSERT INTO login_bonuses (user_id, last_date, consecutive_days) "
        "VALUES (1, NULL, 0), (2, '2026-01-01', 2)",
        {});
    run("INSERT INTO limited_items (id, item_id, price_paid_gems, "
        "stock_total, sale_starts_at, sale_ends_at) "
        "VALUES (1, 1001, 100, 10, $1, $2)",
        {kStart, kEnd});
    run("INSERT INTO limited_item_stocks (limited_item_id, stock_total, "
        "price_paid_gems, sale_starts_at, sale_ends_at, reserved_count, "
        "sold_count) VALUES (1, 10, 100, $1, $2, 2, 0)",
        {kStart, kEnd});
    run("INSERT INTO limited_item_reservations "
        "(limited_item_id, user_id, reserved_at) VALUES (1, 1, $1), (1, 2, $1)",
        {kStart});
  }

  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  // 予約のない限定アイテム 2 を足す。
  void add_limited_item_2() {
    run("INSERT INTO limited_items (id, item_id, price_paid_gems, "
        "stock_total, sale_starts_at, sale_ends_at) "
        "VALUES (2, 1002, 100, 10, $1, $2)",
        {kStart, kEnd});
    run("INSERT INTO limited_item_stocks (limited_item_id, stock_total, "
        "price_paid_gems, sale_starts_at, sale_ends_at, reserved_count, "
        "sold_count) VALUES (2, 10, 100, $1, $2, 0, 0)",
        {kStart, kEnd});
  }

  http::Response put_item(const std::string& id, const std::string& body) {
    return run_to_end(
        limited_item_handler()(make_exchange(body, {{"limited_item_id", id}})),
        *connection_);
  }

  http::Response put_user(const std::string& id, const std::string& body) {
    return run_to_end(user_handler(items_, quests_, clock_)(
                          make_exchange(body, {{"user_id", id}})),
                      *connection_);
  }

  std::int64_t friend_requests() {
    return connection_->begin()
        ->execute("SELECT count(*) FROM friend_requests", {})
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  std::int64_t receipts() {
    return connection_->begin()
        ->execute("SELECT count(*) FROM receipts", {})
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  const master::Items items_ = make_items();
  const master::Quests quests_ = make_quests();
  const sim::SystemClock clock_;
  std::unique_ptr<db::Connection> connection_ = connect();
};

nlohmann::json json_of(const http::Response& response) {
  EXPECT_EQ(response.status, 200) << response.body;
  EXPECT_EQ(response.content_type, "application/json");
  return nlohmann::json::parse(response.body);
}

void expect_error(const http::Response& response, int status,
                  const std::string& code) {
  EXPECT_EQ(response.status, status);
  EXPECT_EQ(error_code(response), code);
}

TEST_F(StateHandlersDatabaseTest, ChangesLimitedItem) {
  const nlohmann::json expected = {
      {"id", 1},
      {"item_id", 1001},
      {"price_paid_gems", 1'000'000'000'000'000},
      {"stock_total", 1'000'000'000},
      {"reserved_count", 0},
      {"sold_count", 0},
      {"remaining", 1'000'000'000},
      {"sale_starts_at", "1970-01-01T00:00:00.000Z"},
      {"sale_ends_at", "8999-12-31T23:59:59.999Z"},
      {"my_status", "none"}};
  EXPECT_EQ(
      json_of(put_item("1", R"({"stock_total":1000000000,)"
                            R"("price_paid_gems":1000000000000000,)"
                            R"("sale_starts_at":"1970-01-01T09:00:00+09:00",)"
                            R"("sale_ends_at":"8999-12-31T23:59:59.9999Z",)"
                            R"("clear_records":true})")),
      expected);
  EXPECT_EQ(json_of(put_item("1", "{}")), expected);
}

TEST_F(StateHandlersDatabaseTest, RejectsLimitedItemWithoutChange) {
  const auto before = json_of(put_item("1", "{}"));
  EXPECT_EQ(before["reserved_count"], 2);
  expect_error(put_item("2", "{}"), 404, "limited_item_not_found");
  expect_error(put_item("1", R"({"stock_total":1,"price_paid_gems":1})"), 409,
               "stock_below_reserved");
  expect_error(
      put_item(
          "1",
          R"({"sale_starts_at":"2027-01-01T00:00:00Z","price_paid_gems":1})"),
      400, "invalid_parameter");
  EXPECT_EQ(json_of(put_item("1", R"({"clear_records":false})")), before);
}

TEST_F(StateHandlersDatabaseTest, ChangesOnlyGivenExpirationsOfUser) {
  nlohmann::json expected = {
      {"user_id", 1},
      {"access_token_expires_at", "2026-01-01T00:00:00.000Z"},
      {"refresh_token_expires_at", "2027-01-01T00:00:00.000Z"},
      {"wallet", {{"paid_gems", 1}, {"free_gems", 2}, {"coins", 3}}},
      {"stamina", {{"current", 7}, {"updated_at", "2026-01-01T00:00:00.000Z"}}},
      {"inventory", nlohmann::json::array()},
      {"presents", nlohmann::json::array()},
      {"last_login_bonus_date", nullptr},
      {"login_bonus_consecutive_days", 0},
      {"quest_in_progress", nullptr},
      {"limited_items", nlohmann::json::array({{{"limited_item_id", 1},
                                                {"status", "reserved"}}})}};
  const auto other = json_of(put_user("2", "{}"));
  EXPECT_EQ(json_of(put_user("1", "{}")), expected);

  expected["access_token_expires_at"] = "2030-01-01T00:00:00.123Z";
  EXPECT_EQ(
      json_of(put_user(
          "1",
          R"({"access_token_expires_at":"2030-01-01T09:00:00.1239+09:00"})")),
      expected);
  expected["refresh_token_expires_at"] = "1970-01-01T00:00:00.000Z";
  EXPECT_EQ(json_of(put_user(
                "1", R"({"refresh_token_expires_at":"1970-01-01T00:00:00Z"})")),
            expected);
  expected["access_token_expires_at"] = "2031-01-01T00:00:00.000Z";
  expected["refresh_token_expires_at"] = "2032-01-01T00:00:00.000Z";
  EXPECT_EQ(json_of(put_user(
                "1", R"({"access_token_expires_at":"2031-01-01T00:00:00Z",)"
                     R"("refresh_token_expires_at":"2032-01-01T00:00:00Z"})")),
            expected);
  EXPECT_EQ(json_of(put_user("1", "{}")), expected);
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, ChangesOnlyGivenWalletAndStaminaOfUser) {
  auto expected = json_of(put_user("1", "{}"));
  const auto other = json_of(put_user("2", "{}"));

  // 省いた項目が 0 になっても気付けるように、残す値は 0 にしない
  expected["wallet"]["free_gems"] = 8;
  EXPECT_EQ(json_of(put_user("1", R"({"wallet":{"free_gems":8}})")), expected);
  expected["wallet"]["paid_gems"] = 1'000'000'000'000'000;
  expected["wallet"]["coins"] = 0;
  EXPECT_EQ(json_of(put_user(
                "1", R"({"wallet":{"paid_gems":1000000000000000,"coins":0}})")),
            expected);
  expected["stamina"] = {{"current", 1'000'000'000},
                         {"updated_at", "2029-12-31T15:00:00.123Z"}};
  EXPECT_EQ(json_of(put_user(
                "1", R"({"stamina":{"current":1000000000,)"
                     R"("updated_at":"2030-01-01T00:00:00.1239+09:00"}})")),
            expected);
  EXPECT_EQ(json_of(put_user("1", R"({"wallet":{}})")), expected);
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, ReplacesInventoryOfOnlyThatUser) {
  json_of(put_user("2", R"({"inventory":[{"item_id":4001,"quantity":5}]})"));
  const auto other = json_of(put_user("2", "{}"));
  json_of(put_user("1", R"({"inventory":[{"item_id":4001,"quantity":7}]})"));

  // 重ねられないアイテムは、2 つ書ける
  const auto changed = json_of(put_user(
      "1", R"({"inventory":[{"item_id":4001,"quantity":99},)"
           R"({"item_id":1001,"quantity":1},{"item_id":1001,"quantity":1}]})"));
  const auto& slots = changed["inventory"];
  ASSERT_EQ(slots.size(), 3U) << changed;
  // 返す順は、所持品の一覧と同じ
  EXPECT_EQ(slots[0]["item_id"], 1001);
  EXPECT_EQ(slots[1]["item_id"], 1001);
  EXPECT_LT(slots[0]["item_uid"], slots[1]["item_uid"]);
  EXPECT_EQ(slots[2]["item_id"], 4001);
  EXPECT_EQ(slots[2]["quantity"], 99);

  // 省くと変えず、空の配列では空にする
  EXPECT_EQ(json_of(put_user("1", R"({"wallet":{"coins":3}})")), changed);
  EXPECT_EQ(json_of(put_user("1", R"({"inventory":[]})"))["inventory"],
            nlohmann::json::array());
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, RejectsUnknownItemWithoutChange) {
  json_of(put_user("1", R"({"inventory":[{"item_id":4001,"quantity":7}]})"));
  const auto before = json_of(put_user("1", "{}"));
  const std::string body =
      R"({"wallet":{"coins":9},"inventory":[{"item_id":1001,"quantity":1},)"
      R"({"item_id":9999,"quantity":1}]})";
  expect_error(put_user("1", body), 422, "unknown_reference");
  // ユーザーがいないことを、先に返す
  expect_error(put_user("3", body), 404, "user_not_found");
  EXPECT_EQ(json_of(put_user("1", "{}")), before);
}

TEST_F(StateHandlersDatabaseTest, ReplacesPresentsOfOnlyThatUser) {
  const std::string coins =
      R"({"reward":{"type":"coins","item_id":null,"quantity":1000000000}})";
  json_of(put_user("2", R"({"presents":[)" + coins + "]}"));
  const auto other = json_of(put_user("2", "{}"));
  json_of(put_user("1", R"({"presents":[)" + coins + "," + coins + "]}"));
  // 受け取ったものも消す
  run("UPDATE presents SET received_at = $1 WHERE user_id = 1", {kStart});

  const auto changed = json_of(put_user(
      "1",
      R"({"presents":[{"reward":{"type":"item","item_id":1001,)"
      R"("quantity":100},"message":"","created_at":"2030-01-01T00:00:00Z",)"
      R"("expires_at":"2029-01-01T00:00:00Z"},)"
      R"({"reward":{"type":"free_gems","item_id":null,"quantity":1},)"
      R"("created_at":"2030-01-01T00:00:01Z","expires_at":null}]})"));
  // 新しい順。期限が切れたものも返す
  EXPECT_EQ(
      changed["presents"],
      nlohmann::json::array(
          {{{"reward",
             {{"type", "free_gems"}, {"item_id", nullptr}, {"quantity", 1}}},
            {"message", "テスト用のプレゼント"},
            {"created_at", "2030-01-01T00:00:01.000Z"},
            {"expires_at", nullptr}},
           {{"reward",
             {{"type", "item"}, {"item_id", 1001}, {"quantity", 100}}},
            {"message", ""},
            {"created_at", "2030-01-01T00:00:00.000Z"},
            {"expires_at", "2029-01-01T00:00:00.000Z"}}}));

  EXPECT_EQ(json_of(put_user("1", "{}")), changed);
  expect_error(
      put_user("1", R"({"wallet":{"coins":9},"presents":[{"reward":)"
                    R"({"type":"item","item_id":9999,"quantity":1}}]})"),
      422, "unknown_reference");
  EXPECT_EQ(json_of(put_user("1", "{}")), changed);
  EXPECT_EQ(json_of(put_user("1", R"({"presents":[]})"))["presents"],
            nlohmann::json::array());
  EXPECT_EQ(connection_->begin()
                ->execute("SELECT count(*) FROM presents WHERE user_id = 1", {})
                .rows.at(0)
                .at(0)
                .get<std::int64_t>(),
            0);
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, ChangesLoginBonusOfOnlyThatUser) {
  auto expected = json_of(put_user("1", "{}"));
  const auto other = json_of(put_user("2", "{}"));
  EXPECT_EQ(other["last_login_bonus_date"], "2026-01-01");
  EXPECT_EQ(other["login_bonus_consecutive_days"], 2);

  struct Case {
    std::string body;
    nlohmann::json date;
    std::int32_t days;
  };
  // 前の行で変えた状態から、順に変える
  const std::vector<Case> cases{
      {R"({"login_bonus_consecutive_days":3})", nullptr, 3},
      {R"({"last_login_bonus_date":"2028-02-29"})", "2028-02-29", 1},
      {R"({"login_bonus_consecutive_days":1000000000})", "2028-02-29",
       1'000'000'000},
      {"{}", "2028-02-29", 1'000'000'000},
      {R"({"last_login_bonus_date":"1970-01-01"})", "1970-01-01", 1},
      {R"({"last_login_bonus_date":"8999-12-31",)"
       R"("login_bonus_consecutive_days":8})",
       "8999-12-31", 8},
      {R"({"last_login_bonus_date":null})", nullptr, 0},
      {R"({"last_login_bonus_date":null,"login_bonus_consecutive_days":5})",
       nullptr, 5}};
  for (const Case& change : cases) {
    SCOPED_TRACE(change.body);
    expected["last_login_bonus_date"] = change.date;
    expected["login_bonus_consecutive_days"] = change.days;
    EXPECT_EQ(json_of(put_user("1", change.body)), expected);
  }
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, RejectsLoginBonusDateWithoutDays) {
  const std::string both =
      R"({"wallet":{"coins":9},"last_login_bonus_date":"2026-01-02",)"
      R"("login_bonus_consecutive_days":0})";
  const auto before = json_of(put_user("1", "{}"));
  expect_error(put_user("1", both), 400, "invalid_parameter");
  EXPECT_EQ(json_of(put_user("1", "{}")), before);
  // ユーザーがいないことを、先に返す
  expect_error(put_user("3", both), 404, "user_not_found");

  // マスターにないアイテムより先に返す
  const auto with_unknown_item = [](int days) {
    return R"({"presents":[{"reward":)"
           R"({"type":"item","item_id":9999,"quantity":1}}],)"
           R"("last_login_bonus_date":"2026-01-02",)"
           R"("login_bonus_consecutive_days":)" +
           std::to_string(days) + "}";
  };
  expect_error(put_user("1", with_unknown_item(0)), 400, "invalid_parameter");
  expect_error(put_user("1", with_unknown_item(1)), 422, "unknown_reference");

  // 書かなかった日付は、今の値で確かめる
  const auto other = json_of(put_user("2", "{}"));
  expect_error(put_user("2", R"({"wallet":{"coins":9},)"
                             R"("login_bonus_consecutive_days":0})"),
               400, "invalid_parameter");
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, ReplacesQuestInProgressOfOnlyThatUser) {
  const auto body = [](int quest_id, const std::string& started_at) {
    return nlohmann::json(
               {{"quest_in_progress",
                 {{"quest_id", quest_id}, {"started_at", started_at}}}})
        .dump();
  };
  auto expected = json_of(put_user("1", "{}"));
  json_of(put_user("2", body(10, "2026-01-01T00:00:00Z")));
  const auto other = json_of(put_user("2", "{}"));

  // 2 回目は、進行中のものを置き換える
  json_of(put_user("1", body(10, "2026-01-01T00:00:00Z")));
  expected["quest_in_progress"] = {{"quest_id", 10},
                                   {"started_at", "2025-12-31T15:00:00.123Z"}};
  EXPECT_EQ(json_of(put_user("1", body(10, "2026-01-01T00:00:00.1239+09:00"))),
            expected);
  // 省くと変えない
  EXPECT_EQ(json_of(put_user("1", "{}")), expected);

  const std::string unknown =
      R"({"wallet":{"coins":9},"quest_in_progress":)"
      R"({"quest_id":11,"started_at":"2026-01-01T00:00:00Z"}})";
  expect_error(put_user("1", unknown), 422, "unknown_reference");
  // ユーザーがいないことを、先に返す
  expect_error(put_user("3", unknown), 404, "user_not_found");
  EXPECT_EQ(json_of(put_user("1", "{}")), expected);

  expected["quest_in_progress"] = nullptr;
  EXPECT_EQ(json_of(put_user("1", R"({"quest_in_progress":null})")), expected);
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, WritesNeitherQuestNorLoginBonusIfOneFails) {
  const auto body = [](int quest_id, int days) {
    return nlohmann::json({{"quest_in_progress",
                            {{"quest_id", quest_id},
                             {"started_at", "2026-01-01T00:00:00Z"}}},
                           {"last_login_bonus_date", "2026-01-02"},
                           {"login_bonus_consecutive_days", days}})
        .dump();
  };
  auto expected = json_of(put_user("1", "{}"));
  expect_error(put_user("1", body(10, 0)), 400, "invalid_parameter");
  expect_error(put_user("1", body(11, 3)), 422, "unknown_reference");
  // どちらも誤りなら、ログインボーナスを先に返す
  expect_error(put_user("1", body(11, 0)), 400, "invalid_parameter");
  EXPECT_EQ(json_of(put_user("1", "{}")), expected);

  expected["quest_in_progress"] = {{"quest_id", 10},
                                   {"started_at", "2026-01-01T00:00:00.000Z"}};
  expected["last_login_bonus_date"] = "2026-01-02";
  expected["login_bonus_consecutive_days"] = 3;
  EXPECT_EQ(json_of(put_user("1", body(10, 3))), expected);
}

TEST_F(StateHandlersDatabaseTest, ChangesLimitedItemsOfOnlyThatUser) {
  add_limited_item_2();
  const auto counts = [this](const std::string& id) {
    const auto item = json_of(put_item(id, "{}"));
    return std::vector<int>{item["reserved_count"].get<int>(),
                            item["sold_count"].get<int>()};
  };
  auto expected = json_of(put_user("1", "{}"));
  const auto other = json_of(put_user("2", "{}"));

  // 書いた順ではなく、番号の順に返す
  expected["limited_items"] =
      nlohmann::json::array({{{"limited_item_id", 1}, {"status", "purchased"}},
                             {{"limited_item_id", 2}, {"status", "reserved"}}});
  EXPECT_EQ(
      json_of(put_user(
          "1", R"({"limited_items":[{"limited_item_id":2,"status":"reserved"},)"
               R"({"limited_item_id":1,"status":"purchased"}]})")),
      expected);
  EXPECT_EQ(counts("1"), (std::vector<int>{2, 1}));
  EXPECT_EQ(counts("2"), (std::vector<int>{1, 0}));
  // 省くと変えない。空の配列も、書いたものがないので変えない
  EXPECT_EQ(json_of(put_user("1", "{}")), expected);
  EXPECT_EQ(json_of(put_user("1", R"({"limited_items":[]})")), expected);

  expected["limited_items"].erase(std::size_t{0});
  EXPECT_EQ(
      json_of(put_user(
          "1", R"({"limited_items":[{"limited_item_id":1,"status":"none"}]})")),
      expected);
  EXPECT_EQ(counts("1"), (std::vector<int>{1, 0}));
  EXPECT_EQ(json_of(put_user("2", "{}")), other);
}

TEST_F(StateHandlersDatabaseTest, RejectsLimitedItemsWithoutChange) {
  add_limited_item_2();
  // 1 の在庫を、ユーザー 2 の予約の分だけにする
  json_of(put_user(
      "1", R"({"limited_items":[{"limited_item_id":1,"status":"none"}]})"));
  run("UPDATE limited_item_stocks SET stock_total = 1 "
      "WHERE limited_item_id = 1",
      {});
  const auto before = json_of(put_user("1", "{}"));
  const auto item = json_of(put_item("2", "{}"));

  const std::string changes = R"({"wallet":{"coins":9},"limited_items":[)"
                              R"({"limited_item_id":2,"status":"reserved"},)"
                              R"({"limited_item_id":1,"status":"reserved"})";
  const std::string over_stock = changes + "]}";
  const std::string unknown =
      changes + R"(,{"limited_item_id":3,"status":"none"}]})";
  expect_error(put_user("1", over_stock), 409, "out_of_stock");
  // 在庫が足りないことより、先に返す
  expect_error(put_user("1", unknown), 422, "unknown_reference");
  // ユーザーがいないことを、先に返す
  expect_error(put_user("3", over_stock), 404, "user_not_found");
  expect_error(put_user("3", unknown), 404, "user_not_found");
  EXPECT_EQ(json_of(put_user("1", "{}")), before);
  EXPECT_EQ(json_of(put_item("2", "{}")), item);
}

TEST_F(StateHandlersDatabaseTest, MissingRowChangesNothing) {
  const auto before = json_of(put_user("1", "{}"));
  run("DELETE FROM staminas WHERE user_id = 1", {});
  EXPECT_THROW(put_user("1", R"({"wallet":{"coins":9}})"), std::runtime_error);
  run("INSERT INTO staminas (user_id, current, updated_at) VALUES (1, 7, $1)",
      {kStart});
  EXPECT_EQ(json_of(put_user("1", "{}")), before);
}

TEST_F(StateHandlersDatabaseTest, ListsTokensByExpiry) {
  const sim::SystemClock system_clock;
  sim::AdjustableClock clock(system_clock);
  clock.set_fixed(kStart);
  const auto handler = token_list_handler(clock);
  const auto get = [&](const std::string& query) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.query = query;
    return nlohmann::json::parse(
        run_to_end(handler(exchange), *connection_).body);
  };

  // ユーザー 1 の期限は今と同じ (期限切れ)、2 は今より後 (有効)
  run("UPDATE users SET access_token_expires_at = $1 WHERE id = 2", {kEnd});
  EXPECT_EQ(get("status=expired")["data"].at(0)["user_id"], 1);
  EXPECT_EQ(get("status=expired")["pagination"]["total_count"], 1);
  EXPECT_EQ(get("status=valid")["data"].at(0)["user_id"], 2);
  EXPECT_EQ(get("status=valid")["data"].at(0)["access_token"], "user-2");
  EXPECT_EQ(get("")["pagination"]["total_count"], 2);

  const auto second = get("page=2&page_size=1");
  ASSERT_EQ(second["data"].size(), 1U);
  EXPECT_EQ(second["data"].at(0)["user_id"], 2);
  EXPECT_TRUE(get("page=3&page_size=1")["data"].empty());

  clock.set_fixed(kEnd);
  EXPECT_TRUE(get("status=valid")["data"].empty());
}

TEST_F(StateHandlersDatabaseTest, ReportsUnknownUser) {
  for (const std::string body :
       {"{}", R"({"access_token_expires_at":"2031-01-01T00:00:00Z"})",
        R"({"wallet":{"coins":1}})"}) {
    expect_error(put_user("3", body), 404, "user_not_found");
  }
}

TEST_F(StateHandlersDatabaseTest, ResetClearsIdempotencyKeysOnlyWhenChosen) {
  const sim::SystemClock system_clock;
  sim::AdjustableClock clock(system_clock);
  sim::Random random;
  sim::Injection injection(random, {}, {});
  ranking::TopCache ranking_cache;
  const auto reset = reset_handler(clock, random, injection, ranking_cache);
  const auto count_after = [&](const std::string& body) {
    run("INSERT INTO idempotency_keys (user_id, key, endpoint, request_hash, "
        "status, response_status, response_body, created_at) VALUES "
        "(1, 'a', 'POST /a', repeat('0', 64), 'processing', NULL, NULL, $1), "
        "(1, 'b', 'POST /a', repeat('0', 64), 'completed', 200, '{}', $1) "
        "ON CONFLICT DO NOTHING",
        {kStart});
    EXPECT_EQ(run_to_end(reset(make_exchange(body)), *connection_).status, 204);
    const auto transaction = connection_->begin();
    return transaction->execute("SELECT key FROM idempotency_keys", {})
        .rows.size();
  };
  EXPECT_EQ(count_after(R"({"targets":["limited_items"]})"), 2U);
  EXPECT_EQ(count_after(R"({"targets":["idempotency"]})"), 0U);
  EXPECT_EQ(count_after(""), 0U);
}

TEST_F(StateHandlersDatabaseTest, ResetRestoresLimitedItems) {
  const sim::SystemClock system_clock;
  sim::AdjustableClock clock(system_clock);
  sim::Random random;
  sim::Injection injection(random, {}, {});
  ranking::TopCache ranking_cache;
  const auto reset = reset_handler(clock, random, injection, ranking_cache);

  auto expected = json_of(put_item("1", "{}"));
  expected.update({{"reserved_count", 0}, {"remaining", 10}});
  json_of(put_item("1", R"({"stock_total":5,"price_paid_gems":1,)"
                        R"("sale_ends_at":"2028-01-01T00:00:00Z"})"));
  const http::Response response =
      run_to_end(reset(make_exchange("")), *connection_);
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(json_of(put_item("1", "{}")), expected);
}

TEST_F(StateHandlersDatabaseTest, ResetDeletesFriendRequests) {
  const sim::SystemClock system_clock;
  sim::AdjustableClock clock(system_clock);
  sim::Random random;
  sim::Injection injection(random, {}, {});
  ranking::TopCache ranking_cache;
  const auto reset = reset_handler(clock, random, injection, ranking_cache);
  const auto before = json_of(put_item("1", "{}"));
  for (const std::string body : {R"({"targets":["friend_requests"]})", ""}) {
    SCOPED_TRACE(body);
    run("INSERT INTO friend_requests "
        "(from_user_id, target_user_id, status, created_at) "
        "VALUES (1, 2, 'pending', $1), (2, 1, 'pending', $1)",
        {kStart});
    EXPECT_EQ(run_to_end(reset(make_exchange(body)), *connection_).status, 204);
    EXPECT_EQ(friend_requests(), 0);
    if (!body.empty()) {
      EXPECT_EQ(json_of(put_item("1", "{}")), before);
    }
  }
}

TEST_F(StateHandlersDatabaseTest, ResetDeletesReceipts) {
  const sim::SystemClock system_clock;
  sim::AdjustableClock clock(system_clock);
  sim::Random random;
  sim::Injection injection(random, {}, {});
  ranking::TopCache ranking_cache;
  const auto reset = reset_handler(clock, random, injection, ranking_cache);
  auto expected = json_of(put_user("1", "{}"));
  for (const std::string body : {R"({"targets":["receipts"]})", ""}) {
    SCOPED_TRACE(body);
    if (body.empty()) {
      // すべてを戻すと、限定アイテムの予約も消える
      expected["limited_items"] = nlohmann::json::array();
    }
    run("INSERT INTO receipts (store, receipt, user_id, product_id, "
        "granted_paid_gems, verified_at) "
        "VALUES ('apple', 'gems_120:a', 1, 'gems_120', 120, $1)",
        {kStart});
    EXPECT_EQ(run_to_end(reset(make_exchange(body)), *connection_).status, 204);
    EXPECT_EQ(receipts(), 0);
    EXPECT_EQ(json_of(put_user("1", "{}")), expected);
  }
}

}  // namespace
}  // namespace ghost::admin
