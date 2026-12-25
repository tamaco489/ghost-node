#include "ghost/inventory/inventory_list.hpp"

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

namespace ghost::inventory {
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

class InventoryListDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    run("TRUNCATE users, inventories", {});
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

  void insert(std::int64_t uid, std::int64_t user_id, std::int64_t item_id,
              db::Timestamp acquired_at) {
    run("INSERT INTO inventories "
        "(item_uid, user_id, item_id, quantity, acquired_at) "
        "VALUES ($1, $2, $3, 2, $4)",
        {uid, user_id, item_id, acquired_at});
  }

  // 処理を最後まで進めた 200 の本文を返す。遅延は注入しない。
  nlohmann::json get(const std::string& query, std::int64_t user_id = kUser) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.query = query;
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(user_id)}};
    const server::Step first = inventory_list_handler(clock_, items_)(exchange);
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
      page.ids.push_back(row.at("item_uid").get<std::int64_t>());
    }
    return page;
  }

  const FixedClock clock_;
  std::unique_ptr<db::Connection> connection_ = connect();
  // 種類ごとの ID を、ここから読む
  const master::Items items_ = make_items();

 private:
  master::Items make_items() {
    run("TRUNCATE items", {});
    run("INSERT INTO items "
        "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
        "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
        "(1002, '鋼の剣', 'weapon', 4, 1, NULL), "
        "(3001, '鉄鉱石', 'material', 1, 99, NULL), "
        "(4001, '水薬', 'consumable', 1, 99, 10)",
        {});
    return master::Items(*connection_);
  }
};

TEST_F(InventoryListDatabaseTest, SortsByItemAndUidWithoutOthers) {
  insert(9'000'000'003, kUser, 1001, kNow - 1s);
  // 上と同じアイテムなので、あとに入手しても、番号の小さいこちらが先になる
  insert(2, kUser, 1001, kNow);
  // ミリ秒より下は切り捨てる
  insert(4, kUser, 4001, kNow + 1999us);
  insert(5, kOther, 1001, kNow);
  insert(6, kUser, 1002, kNow);

  EXPECT_EQ(page(""), (Page{{2, 9'000'000'003, 6, 4}, 4}));
  EXPECT_EQ(
      get("page=4&page_size=1"),
      nlohmann::json({{"data",
                       {{{"item_uid", 4},
                         {"item_id", 4001},
                         {"quantity", 2},
                         {"acquired_at", "2026-01-02T00:00:00.001Z"}}}},
                      {"pagination",
                       {{"page", 4}, {"page_size", 1}, {"total_count", 4}}}}));
  EXPECT_EQ(page("", kOther), (Page{{5}, 1}));
}

TEST_F(InventoryListDatabaseTest, FiltersByCategory) {
  EXPECT_EQ(page(""), (Page{{}, 0}));
  insert(1, kUser, 1002, kNow);
  insert(2, kUser, 4001, kNow);
  insert(3, kUser, 1001, kNow);
  insert(4, kOther, 1001, kNow);

  EXPECT_EQ(page("category=weapon"), (Page{{3, 1}, 2}));
  EXPECT_EQ(page("category=weapon&page=2&page_size=1"), (Page{{1}, 2}));
  EXPECT_EQ(page("category=consumable"), (Page{{2}, 1}));
  // 持っていない種類と、マスターにアイテムがない種類
  EXPECT_EQ(page("category=material"), (Page{{}, 0}));
  EXPECT_EQ(page("category=armor"), (Page{{}, 0}));
}

TEST_F(InventoryListDatabaseTest, SplitsRowsIntoPages) {
  for (std::int64_t id = 1; id <= 5; ++id) {
    insert(id, kUser, 1001, kNow);
  }
  EXPECT_EQ(page("page_size=2"), (Page{{1, 2}, 5}));
  EXPECT_EQ(page("page=2&page_size=2"), (Page{{3, 4}, 5}));
  EXPECT_EQ(page("page=3&page_size=2"), (Page{{5}, 5}));
  // 範囲の外のページと、64 ビットの整数を超える位置
  EXPECT_EQ(page("page=4&page_size=2"), (Page{{}, 5}));
  EXPECT_EQ(page("page=9223372036854775807&page_size=100"), (Page{{}, 5}));
}

TEST_F(InventoryListDatabaseTest, ReturnsTwentyRowsByDefault) {
  for (std::int64_t id = 1; id <= 21; ++id) {
    insert(id, kUser, 1001, kNow);
  }
  const nlohmann::json body = get("");
  EXPECT_EQ(body.at("data").size(), 20U);
  EXPECT_EQ(
      body.at("pagination"),
      nlohmann::json({{"page", 1}, {"page_size", 20}, {"total_count", 21}}));
}

}  // namespace
}  // namespace ghost::inventory
