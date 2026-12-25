#include "ghost/inventory/inventory_list.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"

namespace ghost::inventory {
namespace {

constexpr sim::Clock::TimePoint kNow =
    std::chrono::sys_days{std::chrono::year{2026} / 1 / 2};
constexpr std::int64_t kTotal = 250;

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

// 認証の SQL には期限を、件数の SQL には kTotal を、ほかには 1 行を返す接続。
class FakeConnection final : public db::Connection {
 public:
  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

  // 認証を除いた SQL の数
  int reads = 0;
  bool committed = false;
  // 絞り込みに渡された、アイテムの ID の配列
  std::string item_ids;

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& params) override {
      if (sql.find("access_token_expires_at") != std::string::npos) {
        return {.rows = {{kNow + std::chrono::milliseconds{1}}}};
      }
      if (sql.find("ANY") != std::string::npos) {
        connection_.item_ids = params.at(1).get<std::string>();
      }
      ++connection_.reads;
      if (sql.find("count(*)") != std::string::npos) {
        return {.rows = {{kTotal}}};
      }
      return {.rows = {{std::int64_t{7}, std::int64_t{1001}, 3,
                        kNow + std::chrono::microseconds{1999}}}};
    }
    void commit() override { connection_.committed = true; }

   private:
    FakeConnection& connection_;
  };
};

// 武器が 2 つ、消費が 1 つだけのマスター。
master::Items make_items() {
  class ItemsConnection final : public db::Connection {
   public:
    [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
      return std::make_unique<ItemsTransaction>();
    }

   private:
    class ItemsTransaction final : public db::Transaction {
     public:
      db::Result execute(const std::string& /*sql*/,
                         const std::vector<db::Value>& /*params*/) override {
        const db::Value none = std::optional<std::int32_t>();
        return {
            .rows = {{std::int64_t{1001}, "鉄の剣", "weapon", 3, 1, none},
                     {std::int64_t{1002}, "鋼の剣", "weapon", 4, 1, none},
                     {std::int64_t{4001}, "水薬", "consumable", 1, 99, 10}}};
      }
      void commit() override {}
    };
  };
  ItemsConnection connection;
  return master::Items(connection);
}

// 認証とワーカーの処理を終えたあとの、次の 1 歩を返す。
// 引数を取り違えても、認証かクエリの検査で失敗するので、型を分けない
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
server::Step step_after_work(FakeConnection& connection,
                             const std::string& query,
                             const std::string& authorization) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  const FixedClock clock;
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.query = query;
  exchange->request.headers = {{"Authorization", authorization}};
  const server::Step first =
      inventory_list_handler(clock, make_items())(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kGeneral);
  return offload.work(connection)();
}

void expect_error(const server::Step& step, int status,
                  const std::string& code) {
  // Wait ではなく、すぐに応答を返す
  const auto* response = std::get_if<http::Response>(&step.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, status);
  EXPECT_EQ(nlohmann::json::parse(response->body)["error"]["code"], code);
}

nlohmann::json success_body(const server::Step& step) {
  const auto& wait = std::get<server::Wait>(step.action);
  const server::Step last = wait.next();
  const auto& response = std::get<http::Response>(last.action);
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  return nlohmann::json::parse(response.body);
}

TEST(InventoryList, WaitsAfterCommitAndReturnsPage) {
  FakeConnection connection;
  const server::Step step =
      step_after_work(connection, "page=2&page_size=100", "Bearer user-1");
  EXPECT_TRUE(connection.committed);
  EXPECT_EQ(
      success_body(step),
      nlohmann::json(
          {{"data",
            {{{"item_uid", 7},
              {"item_id", 1001},
              {"quantity", 3},
              {"acquired_at", "2026-01-02T00:00:00.001Z"}}}},
           {"pagination",
            {{"page", 2}, {"page_size", 100}, {"total_count", kTotal}}}}));
}

TEST(InventoryList, RejectsInvalidQueryWithoutReading) {
  for (const std::string query :
       {"category=", "category=other", "category=Weapon",
        "category=weapon&category=weapon", "page=0", "page=x",
        "page=9223372036854775808", "page_size=0", "page_size=101",
        "page=1&page=2", "page=%zz"}) {
    SCOPED_TRACE(query);
    FakeConnection connection;
    ASSERT_NO_FATAL_FAILURE(
        expect_error(step_after_work(connection, query, "Bearer user-1"), 400,
                     "invalid_parameter"));
    EXPECT_EQ(connection.reads, 0);
  }
}

TEST(InventoryList, ReportsUnauthorizedBeforeInvalidQuery) {
  FakeConnection connection;
  ASSERT_NO_FATAL_FAILURE(
      expect_error(step_after_work(connection, "page=0", "Bearer invalid"), 401,
                   "unauthorized"));
  EXPECT_EQ(connection.reads, 0);
}

TEST(InventoryList, ReadsOnlyCountWhenOffsetOverflows) {
  FakeConnection connection;
  const nlohmann::json body = success_body(step_after_work(
      connection, "page=9223372036854775807&page_size=100", "Bearer user-1"));
  EXPECT_EQ(body["data"], nlohmann::json::array());
  EXPECT_EQ(body["pagination"]["page"], 9'223'372'036'854'775'807);
  EXPECT_EQ(body["pagination"]["total_count"], kTotal);
  EXPECT_EQ(connection.reads, 1);
}

TEST(InventoryList, PassesItemIdsOfCategory) {
  const auto ids_of = [](const std::string& category) {
    FakeConnection connection;
    success_body(
        step_after_work(connection, "category=" + category, "Bearer user-1"));
    return connection.item_ids;
  };
  EXPECT_EQ(ids_of("weapon"), "{1001,1002}");
  EXPECT_EQ(ids_of("consumable"), "{4001}");
  // アイテムがない種類では、どの枠にも当てはまらない
  EXPECT_EQ(ids_of("armor"), "{}");
}

}  // namespace
}  // namespace ghost::inventory
