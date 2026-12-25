#include "ghost/inventory/slots.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/auth.hpp"
#include "ghost/inventory/discard.hpp"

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

// ロックを待っている接続が現れるまで待つ。期限までに現れなければ false を返す。
bool wait_for_blocked(db::Connection& connection) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto blocked = connection.begin()
                             ->execute(
                                 "SELECT count(*) FROM pg_stat_activity "
                                 "WHERE datname = current_database() "
                                 "AND wait_event_type = 'Lock'",
                                 {})
                             .rows.at(0)
                             .at(0)
                             .get<std::int64_t>();
    if (blocked > 0) {
      return true;
    }
    std::this_thread::sleep_for(1ms);
  }
  return false;
}

// 1 つの枠の、番号、アイテム、数。
using Row = std::vector<std::int64_t>;

class SlotsDatabaseTest : public ::testing::Test {
 protected:
  // kUser に 1 と 2、kOther に 3 の枠を入れる
  void SetUp() override {
    run("TRUNCATE users, inventories RESTART IDENTITY", {});
    for (const std::int64_t id : {kUser, kOther}) {
      run("INSERT INTO users (id, name, level, created_at, "
          "access_token_expires_at, refresh_token_expires_at) "
          "VALUES ($1, 'test', 1, $2, $3, $3)",
          {id, kNow, kNow + 1ms});
    }
    run("INSERT INTO inventories "
        "(item_uid, user_id, item_id, quantity, acquired_at) VALUES "
        "(1, $1, 4001, 5, $3), (2, $1, 1001, 1, $3), (3, $2, 4001, 7, $3)",
        {kUser, kOther, kNow + 1999us});
    // 上で決めた番号と重ならないようにする
    run("ALTER TABLE inventories ALTER COLUMN item_uid RESTART WITH 100", {});
  }

  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  std::vector<Row> rows(std::int64_t user_id) {
    std::vector<Row> rows;
    for (const Slot& slot : read_slots(*connection_->begin(), user_id)) {
      rows.push_back({slot.item_uid, slot.item_id, slot.quantity});
    }
    return rows;
  }

  // 処理を最後まで進める。遅延は注入しない。
  http::Response discard(const std::string& item_uid,
                         db::Connection& connection) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->parameters = {{"item_uid", item_uid}};
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(kUser)}};
    server::Step step = discard_handler(clock_)(exchange);
    step = std::get<server::Offload>(step.action).work(connection)();
    if (auto* wait = std::get_if<server::Wait>(&step.action)) {
      return std::get<http::Response>(wait->next().action);
    }
    return std::get<http::Response>(step.action);
  }

  const FixedClock clock_;
  std::unique_ptr<db::Connection> connection_ = connect();
};

std::string code_of(const http::Response& response) {
  return nlohmann::json::parse(response.body)["error"]["code"];
}

TEST_F(SlotsDatabaseTest, FindsOnlyOwnSlot) {
  const auto transaction = connection_->begin();
  const auto slot = find_slot(*transaction, kUser, 1);
  if (!slot) {
    FAIL() << "自分の枠がない";
  }
  EXPECT_EQ(to_json(*slot),
            nlohmann::json({{"item_uid", 1},
                            {"item_id", 4001},
                            {"quantity", 5},
                            {"acquired_at", "2026-01-02T00:00:00.001Z"}}));
  EXPECT_FALSE(find_slot(*transaction, kUser, 3));
  EXPECT_FALSE(find_slot(*transaction, kUser, 4));
}

TEST_F(SlotsDatabaseTest, TakesFromSlotUntilItIsGone) {
  const auto take = [this](std::int32_t quantity) {
    const auto transaction = connection_->begin();
    const auto slot = find_slot(*transaction, kUser, 1);
    const std::int32_t left =
        take_from_slot(*transaction, slot.value(), quantity);
    transaction->commit();
    return left;
  };
  for (const std::int32_t quantity : {-1, 0, 6}) {
    SCOPED_TRACE(quantity);
    EXPECT_THROW(take(quantity), std::invalid_argument);
  }
  EXPECT_EQ(take(2), 3);
  EXPECT_EQ(rows(kUser), (std::vector<Row>{{2, 1001, 1}, {1, 4001, 3}}));
  EXPECT_EQ(take(3), 0);
  EXPECT_EQ(rows(kUser), (std::vector<Row>{{2, 1001, 1}}));
  EXPECT_EQ(rows(kOther), (std::vector<Row>{{3, 4001, 7}}));
}

TEST_F(SlotsDatabaseTest, FailsToTakeFromMissingSlot) {
  const auto transaction = connection_->begin();
  for (const std::int32_t quantity : {1, 2}) {
    SCOPED_TRACE(quantity);
    EXPECT_THROW(take_from_slot(*transaction,
                                {.item_uid = 4,
                                 .item_id = 4001,
                                 .quantity = 2,
                                 .acquired_at = kNow},
                                quantity),
                 std::runtime_error);
  }
}

TEST_F(SlotsDatabaseTest, TakesFromOldestSlotsFirst) {
  // 4 は 1 より古く、5 は 1 と同じ日時
  run("INSERT INTO inventories "
      "(item_uid, user_id, item_id, quantity, acquired_at) VALUES "
      "(5, $1, 4001, 5, $2), (4, $1, 4001, 5, $3)",
      {kUser, kNow + 1999us, kNow});
  const auto transaction = connection_->begin();
  const auto slots = read_oldest_slots(*transaction, kUser, 4001);
  std::vector<std::int64_t> item_uids;
  item_uids.reserve(slots.size());
  for (const Slot& slot : slots) {
    item_uids.push_back(slot.item_uid);
  }
  EXPECT_EQ(item_uids, (std::vector<std::int64_t>{4, 1, 5}));
  EXPECT_EQ(total_quantity(slots), 15);
  for (const std::int64_t quantity : {-1, 0, 16}) {
    SCOPED_TRACE(quantity);
    EXPECT_THROW(take_from_slots(*transaction, slots, quantity),
                 std::invalid_argument);
  }
  take_from_slots(*transaction, slots, 7);
  transaction->commit();
  EXPECT_EQ(rows(kUser),
            (std::vector<Row>{{2, 1001, 1}, {1, 4001, 3}, {5, 4001, 5}}));
  EXPECT_EQ(rows(kOther), (std::vector<Row>{{3, 4001, 7}}));
}

TEST_F(SlotsDatabaseTest, ReplacesSlotsInGivenOrder) {
  const auto replace = [this](const std::vector<NewSlot>& slots) {
    const auto transaction = connection_->begin();
    replace_slots(*transaction, kUser, slots, kNow);
    transaction->commit();
  };
  replace({{.item_id = 4001, .quantity = 99},
           {.item_id = 1001, .quantity = 1},
           {.item_id = 1001, .quantity = 1}});
  EXPECT_EQ(rows(kUser), (std::vector<Row>{
                             {101, 1001, 1}, {102, 1001, 1}, {100, 4001, 99}}));
  EXPECT_EQ(read_slots(*connection_->begin(), kUser).at(0).acquired_at, kNow);
  replace({});
  EXPECT_EQ(rows(kUser), std::vector<Row>());
  EXPECT_EQ(rows(kOther), (std::vector<Row>{{3, 4001, 7}}));
}

TEST_F(SlotsDatabaseTest, DiscardsWholeSlotOnce) {
  const http::Response discarded = discard("1", *connection_);
  EXPECT_EQ(discarded.status, 204);
  EXPECT_EQ(discarded.body, "");
  EXPECT_EQ(rows(kUser), (std::vector<Row>{{2, 1001, 1}}));

  const http::Response again = discard("1", *connection_);
  EXPECT_EQ(again.status, 404);
  EXPECT_EQ(code_of(again), "item_not_found");
}

TEST_F(SlotsDatabaseTest, DoesNotDiscardSlotOfOtherUser) {
  const http::Response others = discard("3", *connection_);
  EXPECT_EQ(others.status, 404);
  // ない枠と、番号のほかは同じ応答にする
  std::string missing = discard("4", *connection_).body;
  missing.replace(missing.find("item 4"), 6, "item 3");
  EXPECT_EQ(others.body, missing);
  EXPECT_EQ(rows(kOther), (std::vector<Row>{{3, 4001, 7}}));

  for (const std::string item_uid : {"0", "-1", "x", "9223372036854775808"}) {
    SCOPED_TRACE(item_uid);
    const http::Response invalid = discard(item_uid, *connection_);
    EXPECT_EQ(invalid.status, 400);
    EXPECT_EQ(code_of(invalid), "invalid_parameter");
  }
}

// 枠を読んでから減らす処理の途中で、枠が消えないように
TEST_F(SlotsDatabaseTest, WaitsForLockOfUserBeforeDiscard) {
  const auto holder = connect();
  auto locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));
  const auto worker = connect();
  auto discarded = std::async(std::launch::async,
                              [&] { return discard("1", *worker).status; });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  locked->commit();
  EXPECT_EQ(discarded.get(), 204);
}

}  // namespace
}  // namespace ghost::inventory
