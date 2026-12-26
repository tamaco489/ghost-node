#include "ghost/history/history_list.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/history/history_entry.hpp"

namespace ghost::history {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};
constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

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

struct Page {
  // data の番号を、返った順に並べたもの
  std::vector<std::int64_t> ids;
  std::int64_t total_count = 0;

  bool operator==(const Page&) const = default;
};

class HistoryListDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    run("TRUNCATE users, histories", {});
    for (const std::int64_t id : {kUser, kOther}) {
      run("INSERT INTO users (id, name, level, created_at, "
          "access_token_expires_at, refresh_token_expires_at) "
          "VALUES ($1, 'test', 1, $2, $3, $3)",
          {id, kNow, kNow + 1ms});
    }
  }

  // 1 つの SQL だけのトランザクションを確定する。
  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  void insert(std::int64_t id, std::int64_t user_id, const std::string& type,
              db::Timestamp created_at) {
    run("INSERT INTO histories (id, user_id, type, summary, created_at) "
        "VALUES ($1, $2, $3, $4, $5)",
        {id, user_id, type, "履歴 " + std::to_string(id), created_at});
  }

  // 処理を最後まで進めた 200 の本文を返す。遅延は注入しない。
  nlohmann::json get(const std::string& query, std::int64_t user_id = kUser) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.query = query;
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(user_id)}};
    const server::Step first = history_list_handler(clock_)(exchange);
    const server::Step wait =
        std::get<server::Offload>(first.action).work(*connection_)();
    const server::Step last = std::get<server::Wait>(wait.action).next();
    const auto& response = std::get<http::Response>(last.action);
    EXPECT_EQ(response.status, 200);
    return nlohmann::json::parse(response.body);
  }

  Page page(const std::string& query, std::int64_t user_id = kUser) {
    const nlohmann::json body = get(query, user_id);
    Page page{.ids = {},
              .total_count =
                  body.at("pagination").at("total_count").get<std::int64_t>()};
    for (const auto& row : body.at("data")) {
      page.ids.push_back(row.at("id").get<std::int64_t>());
    }
    return page;
  }

  const FixedClock clock_;
  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(HistoryListDatabaseTest, ReturnsNewestFirstWithoutOthers) {
  insert(1, kUser, "gacha", kNow);
  insert(2, kUser, "synthesis", kNow - 1s);
  insert(3, kOther, "gacha", kNow);
  // 1 と同じ日時なので、番号の大きいこちらが先になる
  insert(9'000'000'004, kUser, "limited_item_purchase", kNow);
  // ミリ秒より下は切り捨てる
  insert(5, kUser, "paid_currency_purchase", kNow + 1999us);

  EXPECT_EQ(page(""), (Page{{5, 9'000'000'004, 1, 2}, 4}));
  EXPECT_EQ(
      get("page_size=1"),
      nlohmann::json({{"data",
                       {{{"id", 5},
                         {"type", "paid_currency_purchase"},
                         {"summary", "履歴 5"},
                         {"created_at", "2026-01-02T00:00:00.001Z"}}}},
                      {"pagination",
                       {{"page", 1}, {"page_size", 1}, {"total_count", 4}}}}));
  EXPECT_EQ(page("", kOther), (Page{{3}, 1}));
}

TEST_F(HistoryListDatabaseTest, FiltersByType) {
  EXPECT_EQ(page(""), (Page{{}, 0}));
  insert(1, kUser, "gacha", kNow);
  insert(2, kUser, "paid_currency_purchase", kNow);
  insert(3, kUser, "limited_item_purchase", kNow);
  insert(4, kUser, "gacha", kNow);
  insert(5, kOther, "gacha", kNow);

  EXPECT_EQ(page("type=gacha"), (Page{{4, 1}, 2}));
  EXPECT_EQ(page("type=gacha&page=2&page_size=1"), (Page{{1}, 2}));
  EXPECT_EQ(page("type=paid_currency_purchase"), (Page{{2}, 1}));
  EXPECT_EQ(page("type=limited_item_purchase"), (Page{{3}, 1}));
  EXPECT_EQ(page("type=synthesis"), (Page{{}, 0}));
}

TEST_F(HistoryListDatabaseTest, ListsAddedEntry) {
  const auto transaction = connection_->begin();
  add_entry(*transaction, {.user_id = kUser,
                           .type = EntryType::kSynthesis,
                           .summary = "説明",
                           .created_at = kNow + 1ms});
  transaction->commit();
  const nlohmann::json body = get("");
  ASSERT_EQ(body.at("data").size(), 1U);
  const nlohmann::json& entry = body.at("data")[0];
  EXPECT_EQ(entry.at("type"), "synthesis");
  EXPECT_EQ(entry.at("summary"), "説明");
  EXPECT_EQ(entry.at("created_at"), "2026-01-02T00:00:00.001Z");
  EXPECT_EQ(page("", kOther), (Page{{}, 0}));
}

TEST_F(HistoryListDatabaseTest, SplitsRowsIntoPages) {
  for (std::int64_t id = 1; id <= 5; ++id) {
    insert(id, kUser, "gacha", kNow);
  }
  EXPECT_EQ(page("page_size=2"), (Page{{5, 4}, 5}));
  EXPECT_EQ(page("page=2&page_size=2"), (Page{{3, 2}, 5}));
  EXPECT_EQ(page("page=3&page_size=2"), (Page{{1}, 5}));
  // 範囲の外のページと、64 ビットの整数を超える位置
  EXPECT_EQ(page("page=4&page_size=2"), (Page{{}, 5}));
  EXPECT_EQ(page("page=9223372036854775807&page_size=100"), (Page{{}, 5}));
}

TEST_F(HistoryListDatabaseTest, ReturnsTwentyRowsByDefault) {
  for (std::int64_t id = 1; id <= 21; ++id) {
    insert(id, kUser, "gacha", kNow);
  }
  const nlohmann::json body = get("");
  EXPECT_EQ(body.at("data").size(), 20U);
  EXPECT_EQ(
      body.at("pagination"),
      nlohmann::json({{"page", 1}, {"page_size", 20}, {"total_count", 21}}));
}

}  // namespace
}  // namespace ghost::history
