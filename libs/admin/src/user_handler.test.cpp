#include "ghost/admin/user_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "test_items.hpp"
#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

server::Step first_step(const std::string& id, const std::string& body) {
  // 返した処理が、あとで参照する
  static const master::Items items = make_items();
  static const master::Quests quests = make_quests();
  static const sim::SystemClock clock;
  return user_handler(items, quests,
                      clock)(make_exchange(body, {{"user_id", id}}));
}

void expect_rejected(const std::string& id, const std::string& body) {
  SCOPED_TRACE(id + " " + body);
  const server::Step step = first_step(id, body);
  // DB を使わずに返す
  const auto* response = std::get_if<http::Response>(&step.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, 400);
  EXPECT_EQ(error_code(*response), "invalid_parameter");
}

TEST(UserHandler, RejectsInvalidRequest) {
  for (const std::string id : {"0", "-1", "01", "a", "9223372036854775808"}) {
    ASSERT_NO_FATAL_FAILURE(expect_rejected(id, "{}"));
  }
  const std::string too_much_stamina =
      R"({"stamina":{"current":1000000001,)"
      R"("updated_at":"2026-01-01T00:00:00Z"}})";
  const std::string unknown_stamina_field =
      R"({"stamina":{"current":1,"updated_at":"2026-01-01T00:00:00Z",)"
      R"("max":1}})";
  for (
      const std::string& body : std::vector<std::string>{
          "",
          "[]",
          R"({"access_token_expires_at":null})",
          R"({"access_token_expires_at":1})",
          R"({"access_token_expires_at":"2026-01-01T00:00:00"})",
          R"({"access_token_expires_at":"1969-12-31T23:59:59.999Z"})",
          R"({"refresh_token_expires_at":"9000-01-01T00:00:00Z"})",
          R"({"user_id":1})",
          R"({"inventory":null})",
          R"({"inventory":{}})",
          R"({"inventory":[1]})",
          R"({"inventory":[{"item_id":4001}]})",
          R"({"inventory":[{"quantity":1}]})",
          R"({"inventory":[{"item_id":0,"quantity":1}]})",
          R"({"inventory":[{"item_id":4001,"quantity":0}]})",
          R"({"inventory":[{"item_id":4001,"quantity":100}]})",
          R"({"inventory":[{"item_id":1001,"quantity":2}]})",
          R"({"inventory":[{"item_id":4001,"quantity":1,"item_uid":1}]})",
          R"({"inventory":[{"item_id":4001,"quantity":1},{"item_id":4001,"quantity":1}]})",
          R"({"wallet":null})",
          R"({"wallet":[]})",
          R"({"wallet":1})",
          R"({"wallet":{"coins":-1}})",
          R"({"wallet":{"coins":1.0}})",
          R"({"wallet":{"coins":null}})",
          R"({"wallet":{"paid_gems":1000000000000001}})",
          R"({"wallet":{"free_gems":1000000000000001}})",
          R"({"wallet":{"coins":1000000000000001}})",
          R"({"wallet":{"coins":1,"gems":1}})",
          R"({"wallet":{"coins":1,"coins":1}})",
          R"({"stamina":null})",
          R"({"stamina":{}})",
          R"({"stamina":{"current":1}})",
          R"({"stamina":{"updated_at":"2026-01-01T00:00:00Z"}})",
          R"({"stamina":{"current":-1,"updated_at":"2026-01-01T00:00:00Z"}})",
          too_much_stamina,
          R"({"stamina":{"current":1,"updated_at":"2026-01-01T00:00:00"}})",
          R"({"stamina":{"current":1,"updated_at":"9000-01-01T00:00:00Z"}})",
          unknown_stamina_field}) {
    ASSERT_NO_FATAL_FAILURE(expect_rejected("1", body));
  }
}

TEST(UserHandler, RejectsInvalidPresents) {
  const auto present = [](const std::string& reward,
                          const std::string& others = "") {
    return R"({"presents":[{"reward":)" + reward + others + "}]}";
  };
  const std::string coins = R"({"type":"coins","item_id":null,"quantity":1})";
  for (const std::string& body : std::vector<std::string>{
           R"({"presents":null})",
           R"({"presents":[{}]})",
           present("null"),
           present(R"({"type":"coins","quantity":1})"),
           present(R"({"type":"coins","item_id":4001,"quantity":1})"),
           present(R"({"type":"item","item_id":null,"quantity":1})"),
           present(R"({"type":"item","item_id":0,"quantity":1})"),
           present(R"({"type":"paid_gems","item_id":null,"quantity":1})"),
           present(R"({"item_id":null,"quantity":1})"),
           present(R"({"type":"coins","item_id":null})"),
           present(R"({"type":"coins","item_id":null,"quantity":0})"),
           present(R"({"type":"coins","item_id":null,"quantity":1000000001})"),
           present(R"({"type":"item","item_id":1001,"quantity":101})"),
           present(R"({"type":"coins","item_id":null,"quantity":1,"x":1})"),
           present(coins, R"(,"id":1)"),
           present(coins, R"(,"message":null)"),
           present(coins, R"(,"message":"a\u0000b")"),
           present(coins, R"(,"created_at":null)"),
           present(coins, R"(,"created_at":"2026-01-01")"),
           present(coins, R"(,"expires_at":"9000-01-01T00:00:00Z")"),
       }) {
    SCOPED_TRACE(body);
    expect_rejected("1", body);
  }
}

TEST(UserHandler, RejectsInvalidLoginBonus) {
  for (const std::string& body : std::vector<std::string>{
           R"({"last_login_bonus_date":""})",
           R"({"last_login_bonus_date":"2026-01-01 "})",
           R"({"last_login_bonus_date":"2026-01-01T00:00:00Z"})",
           R"({"last_login_bonus_date":"1969-12-31"})",
           R"({"last_login_bonus_date":"9000-01-01"})",
           R"({"login_bonus_consecutive_days":-1})",
           R"({"login_bonus_consecutive_days":1000000001})",
       }) {
    SCOPED_TRACE(body);
    expect_rejected("1", body);
  }
}

TEST(UserHandler, RejectsInvalidQuestInProgress) {
  for (const std::string& value : std::vector<std::string>{
           R"({"quest_id":10})",
           R"({"started_at":"2026-01-01T00:00:00Z"})",
           R"({"quest_id":0,"started_at":"2026-01-01T00:00:00Z"})",
           R"({"quest_id":10,"started_at":"9000-01-01T00:00:00Z"})",
           R"({"quest_id":10,"started_at":"2026-01-01T00:00:00Z","x":1})",
       }) {
    SCOPED_TRACE(value);
    expect_rejected("1", std::format(R"({{"quest_in_progress":{}}})", value));
  }
}

TEST(UserHandler, RejectsInvalidLimitedItems) {
  const std::string repeated = R"([{"limited_item_id":1,"status":"none"},)"
                               R"({"limited_item_id":2,"status":"none"},)"
                               R"({"limited_item_id":1,"status":"none"}])";
  for (const std::string& value : std::vector<std::string>{
           "null",
           "{}",
           R"([{"limited_item_id":1}])",
           R"([{"status":"reserved"}])",
           R"([{"limited_item_id":0,"status":"reserved"}])",
           R"([{"limited_item_id":1,"status":null}])",
           R"([{"limited_item_id":1,"status":"Reserved"}])",
           R"([{"limited_item_id":1,"status":"none","x":1}])",
           repeated,
       }) {
    SCOPED_TRACE(value);
    expect_rejected("1", std::format(R"({{"limited_items":{}}})", value));
  }
}

TEST(UserHandler, LocksUserBeforeChange) {
  FakeConnection connection([](const std::string& sql) {
    const db::Timestamp time = std::chrono::sys_days{std::chrono::year{2026} /
                                                     std::chrono::January / 1};
    if (sql.find("FROM wallets") != std::string::npos) {
      const std::int64_t amount = 1;
      return db::Result{.rows = {{amount, amount, amount}}};
    }
    if (sql.find("FROM staminas") != std::string::npos) {
      return db::Result{.rows = {{std::int32_t{1}, time}}};
    }
    if (sql.find("FROM login_bonuses") != std::string::npos) {
      return db::Result{
          .rows = {{std::optional<std::int32_t>(), std::int32_t{0}}}};
    }
    if (sql.find("FROM inventories") != std::string::npos ||
        sql.find("FROM presents") != std::string::npos ||
        sql.find("FROM quest_progress") != std::string::npos ||
        sql.find("FROM limited_item_reservations") != std::string::npos) {
      return db::Result{};
    }
    return db::Result{.rows = {{time, time}}, .affected_rows = 1};
  });
  const http::Response changed = run_to_end(
      first_step("1", R"({"access_token_expires_at":"2026-01-01T00:00:00Z",)"
                      R"("wallet":{"coins":1},)"
                      R"("stamina":{"current":1,)"
                      R"("updated_at":"2026-01-01T00:00:00Z"}})"),
      connection);
  EXPECT_EQ(changed.status, 200);
  ASSERT_EQ(connection.statements.size(), 13U);
  EXPECT_TRUE(connection.statements.at(0).ends_with("FOR UPDATE"));
  EXPECT_TRUE(connection.statements.at(1).starts_with("UPDATE users"));
  EXPECT_TRUE(connection.statements.at(2).starts_with("UPDATE wallets"));
  EXPECT_TRUE(connection.statements.at(3).starts_with("UPDATE staminas"));
  EXPECT_EQ(connection.statements.at(12), "COMMIT");

  // 変える項目がなければ、書き込まない
  connection.statements.clear();
  EXPECT_EQ(run_to_end(first_step("1", R"({"wallet":{}})"), connection).status,
            200);
  for (const std::string& sql : connection.statements) {
    EXPECT_FALSE(sql.starts_with("UPDATE")) << sql;
  }
}

// 購入と逆の順にロックすると、同じユーザーの購入とデッドロックする
TEST(UserHandler, LocksStocksBeforeUser) {
  // 在庫の行はあり、ユーザーはいない
  FakeConnection connection([](const std::string& sql) {
    if (sql.find("FROM limited_item_stocks") != std::string::npos) {
      return db::Result{.rows = {{std::int32_t{1}}}};
    }
    return db::Result{};
  });
  const http::Response response = run_to_end(
      first_step("1",
                 R"({"limited_items":[{"limited_item_id":2,"status":"none"},)"
                 R"({"limited_item_id":1,"status":"reserved"}]})"),
      connection);
  EXPECT_EQ(response.status, 404);
  EXPECT_EQ(error_code(response), "user_not_found");
  ASSERT_EQ(connection.statements.size(), 3U);
  for (const std::string& sql : connection.statements) {
    EXPECT_TRUE(sql.ends_with("FOR UPDATE")) << sql;
  }
  EXPECT_NE(connection.statements.at(0).find("limited_item_stocks"),
            std::string::npos);
  EXPECT_NE(connection.statements.at(1).find("limited_item_stocks"),
            std::string::npos);
  EXPECT_NE(connection.statements.at(2).find("FROM users"), std::string::npos);
}

}  // namespace
}  // namespace ghost::admin
