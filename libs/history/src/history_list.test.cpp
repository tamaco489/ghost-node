#include "ghost/history/history_list.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"

namespace ghost::history {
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

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      if (sql.find("access_token_expires_at") != std::string::npos) {
        return {.rows = {{kNow + std::chrono::milliseconds{1}}}};
      }
      ++connection_.reads;
      if (sql.find("count(*)") != std::string::npos) {
        return {.rows = {{kTotal}}};
      }
      return {.rows = {{std::int64_t{7}, "gacha", "ガチャ 1 を 10 回引いた",
                        kNow + std::chrono::microseconds{1999}}}};
    }
    void commit() override { connection_.committed = true; }

   private:
    FakeConnection& connection_;
  };
};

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
  const server::Step first = history_list_handler(clock)(exchange);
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

TEST(HistoryList, WaitsAfterCommitAndReturnsPage) {
  FakeConnection connection;
  const server::Step step =
      step_after_work(connection, "page=2&page_size=100", "Bearer user-1");
  EXPECT_TRUE(connection.committed);
  EXPECT_EQ(
      success_body(step),
      nlohmann::json(
          {{"data",
            {{{"id", 7},
              {"type", "gacha"},
              {"summary", "ガチャ 1 を 10 回引いた"},
              {"created_at", "2026-01-02T00:00:00.001Z"}}}},
           {"pagination",
            {{"page", 2}, {"page_size", 100}, {"total_count", kTotal}}}}));
}

TEST(HistoryList, RejectsInvalidQueryWithoutReading) {
  for (const std::string query :
       {"type=", "type=other", "type=Gacha", "type=gacha&type=gacha", "page=0",
        "page=x", "page=9223372036854775808", "page_size=0", "page_size=101",
        "page=1&page=2", "page=%zz"}) {
    SCOPED_TRACE(query);
    FakeConnection connection;
    ASSERT_NO_FATAL_FAILURE(
        expect_error(step_after_work(connection, query, "Bearer user-1"), 400,
                     "invalid_parameter"));
    EXPECT_EQ(connection.reads, 0);
  }
}

TEST(HistoryList, ReportsUnauthorizedBeforeInvalidQuery) {
  FakeConnection connection;
  ASSERT_NO_FATAL_FAILURE(
      expect_error(step_after_work(connection, "page=0", "Bearer invalid"), 401,
                   "unauthorized"));
  EXPECT_EQ(connection.reads, 0);
}

TEST(HistoryList, ReadsOnlyCountWhenOffsetOverflows) {
  FakeConnection connection;
  const nlohmann::json body = success_body(step_after_work(
      connection, "page=9223372036854775807&page_size=100", "Bearer user-1"));
  EXPECT_EQ(body["data"], nlohmann::json::array());
  EXPECT_EQ(body["pagination"]["page"], 9'223'372'036'854'775'807);
  EXPECT_EQ(body["pagination"]["total_count"], kTotal);
  EXPECT_EQ(connection.reads, 1);
}

}  // namespace
}  // namespace ghost::history
