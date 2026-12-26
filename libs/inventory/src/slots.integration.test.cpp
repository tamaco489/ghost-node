#include "ghost/inventory/slots.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/auth.hpp"
#include "ghost/inventory/discard.hpp"
#include "ghost/master/items.hpp"
#include "ghost/test_support/clock.hpp"
#include "ghost/test_support/database.hpp"

namespace ghost::inventory {
namespace {

using namespace std::chrono_literals;
using test_support::backend_pid;
using test_support::connect;
using test_support::run;
using test_support::wait_until_blocked;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};
constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

constexpr std::int64_t kSword = 1001;
constexpr std::int64_t kPotion = 4001;

// 1 つの枠の、番号、アイテム、数。
using Row = std::vector<std::int64_t>;

class SlotsDatabaseTest : public ::testing::Test {
 protected:
  // kUser に 1 と 2、kOther に 3 の枠を入れる
  void SetUp() override {
    run(*connection_, "TRUNCATE users, inventories RESTART IDENTITY");
    for (const std::int64_t id : {kUser, kOther}) {
      run(
        *connection_,
        "INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES ($1, 'test', 1, $2, $3, $3)",
        {id, kNow, kNow + 1ms}
      );
    }
    run(
      *connection_,
      "INSERT INTO inventories "
      "(item_uid, user_id, item_id, quantity, acquired_at) VALUES "
      "(1, $1, 4001, 5, $3), (2, $1, 1001, 1, $3), (3, $2, 4001, 7, $3)",
      {kUser, kOther, kNow + 1999us}
    );
    // 上で決めた番号と重ならないようにする
    run(
      *connection_,
      "ALTER TABLE inventories ALTER COLUMN item_uid RESTART WITH 100"
    );
  }

  std::vector<Row> rows(std::int64_t user_id) {
    std::vector<Row> rows;
    for (const Slot& slot : read_slots(*connection_->begin(), user_id)) {
      rows.push_back({slot.item_uid, slot.item_id, slot.quantity});
    }
    return rows;
  }

  // 処理を最後まで進める。遅延は注入しない。
  http::Response discard(
    const std::string& item_uid,
    db::Connection& connection
  ) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->parameters = {{"item_uid", item_uid}};
    exchange->request.headers = {
      {"Authorization", "Bearer user-" + std::to_string(kUser)}
    };
    server::Step step = discard_handler(clock_)(exchange);
    step = std::get<server::Offload>(step.action).work(connection)();
    if (auto* wait = std::get_if<server::Wait>(&step.action)) {
      return std::get<http::Response>(wait->next().action);
    }
    return std::get<http::Response>(step.action);
  }

  const test_support::FixedClock clock_{kNow};
  std::unique_ptr<db::Connection> connection_ = connect();
};

std::string code_of(const http::Response& response) {
  return nlohmann::json::parse(response.body)["error"]["code"];
}

TEST_F(SlotsDatabaseTest, FindsOnlyOwnSlot) {
  const std::unique_ptr<db::Transaction> transaction = connection_->begin();
  const std::optional<Slot> slot = find_slot(*transaction, kUser, 1);
  if (!slot) {
    FAIL() << "自分の枠がない";
  }
  EXPECT_EQ(
    to_json(*slot), nlohmann::json(
                      {{"item_uid", 1},
                       {"item_id", 4001},
                       {"quantity", 5},
                       {"acquired_at", "2026-01-02T00:00:00.001Z"}}
                    )
  );
  EXPECT_FALSE(find_slot(*transaction, kUser, 3));
  EXPECT_FALSE(find_slot(*transaction, kUser, 4));
}

TEST_F(SlotsDatabaseTest, TakesFromSlotUntilItIsGone) {
  const auto take = [this](std::int32_t quantity) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    const std::optional<Slot> slot = find_slot(*transaction, kUser, 1);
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
  const std::unique_ptr<db::Transaction> transaction = connection_->begin();
  for (const std::int32_t quantity : {1, 2}) {
    SCOPED_TRACE(quantity);
    EXPECT_THROW(
      take_from_slot(
        *transaction,
        {.item_uid = 4, .item_id = 4001, .quantity = 2, .acquired_at = kNow},
        quantity
      ),
      std::runtime_error
    );
  }
}

TEST_F(SlotsDatabaseTest, TakesFromOldestSlotsFirst) {
  // 4 は 1 より古く、5 は 1 と同じ日時
  run(
    *connection_,
    "INSERT INTO inventories "
    "(item_uid, user_id, item_id, quantity, acquired_at) VALUES "
    "(5, $1, 4001, 5, $2), (4, $1, 4001, 5, $3)",
    {kUser, kNow + 1999us, kNow}
  );
  const std::unique_ptr<db::Transaction> transaction = connection_->begin();
  const std::vector<Slot> slots = read_oldest_slots(*transaction, kUser, 4001);
  std::vector<std::int64_t> item_uids;
  item_uids.reserve(slots.size());
  for (const Slot& slot : slots) {
    item_uids.push_back(slot.item_uid);
  }
  EXPECT_EQ(item_uids, (std::vector<std::int64_t>{4, 1, 5}));
  EXPECT_EQ(total_quantity(slots), 15);
  for (const std::int64_t quantity : {-1, 0, 16}) {
    SCOPED_TRACE(quantity);
    EXPECT_THROW(
      take_from_slots(*transaction, slots, quantity), std::invalid_argument
    );
  }
  take_from_slots(*transaction, slots, 7);
  transaction->commit();
  EXPECT_EQ(
    rows(kUser), (std::vector<Row>{{2, 1001, 1}, {1, 4001, 3}, {5, 4001, 5}})
  );
  EXPECT_EQ(rows(kOther), (std::vector<Row>{{3, 4001, 7}}));
}

TEST_F(SlotsDatabaseTest, ReplacesSlotsInGivenOrder) {
  const auto replace = [this](const std::vector<NewSlot>& slots) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    replace_slots(*transaction, kUser, slots, kNow);
    transaction->commit();
  };
  replace(
    {{.item_id = 4001, .quantity = 99},
     {.item_id = 1001, .quantity = 1},
     {.item_id = 1001, .quantity = 1}}
  );
  EXPECT_EQ(
    rows(kUser),
    (std::vector<Row>{{101, 1001, 1}, {102, 1001, 1}, {100, 4001, 99}})
  );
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

  const http::Response invalid_id = discard("0", *connection_);
  EXPECT_EQ(invalid_id.status, 400);
  EXPECT_EQ(code_of(invalid_id), "invalid_parameter");
}

// 枠を読んでから減らす処理の途中で、枠が消えないように
TEST_F(SlotsDatabaseTest, WaitsForLockOfUserBeforeDiscard) {
  const std::unique_ptr<db::Connection> holder = connect();
  std::unique_ptr<db::Transaction> locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));
  const std::unique_ptr<db::Connection> worker = connect();
  const std::int32_t pid = backend_pid(*worker->begin());
  std::future<int> discarded = std::async(std::launch::async, [&] {
    return discard("1", *worker).status;
  });
  EXPECT_TRUE(wait_until_blocked(pid));
  locked->commit();
  EXPECT_EQ(discarded.get(), 204);
}

TEST_F(SlotsDatabaseTest, GrantReturnsSlotsAfterChange) {
  // kUser の枠がない状態から始める
  run(*connection_, "DELETE FROM inventories WHERE user_id = $1", {kUser});
  run(*connection_, "TRUNCATE items");
  run(
    *connection_,
    "INSERT INTO items "
    "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
    "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
    "(4001, '水薬', 'consumable', 1, 99, 10)"
  );
  const master::Items items(*connection_);
  const std::unique_ptr<db::Transaction> transaction = connection_->begin();
  const auto grant = [&](std::int64_t item_id, std::int64_t quantity) {
    return grant_item(
      *transaction, kUser, item_id, *items.find(item_id), quantity, kNow
    );
  };
  const Granted swords = grant(kSword, 2);
  EXPECT_EQ(swords.added, 2);
  ASSERT_EQ(swords.slots.size(), 2U);
  EXPECT_LT(swords.slots[0].item_uid, swords.slots[1].item_uid);

  const Granted created = grant(kPotion, 98);
  EXPECT_EQ(created.added, 98);
  const Granted full = grant(kPotion, 2);
  EXPECT_EQ(full.added, 1);
  ASSERT_EQ(full.slots.size(), 1U);
  EXPECT_EQ(full.slots[0].item_uid, created.slots.at(0).item_uid);
  EXPECT_EQ(full.slots[0].quantity, 99);
  const Granted none = grant(kPotion, 1);
  EXPECT_EQ(none.added, 0);
  ASSERT_EQ(none.slots.size(), 1U);
  EXPECT_EQ(none.slots[0].quantity, 99);
  EXPECT_THROW(grant(kPotion, 0), std::invalid_argument);
}

}  // namespace
}  // namespace ghost::inventory
