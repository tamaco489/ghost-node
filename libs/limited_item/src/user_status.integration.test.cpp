#include "ghost/limited_item/user_status.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/limited_item/status.hpp"
#include "ghost/test_support/database.hpp"
#include "test_database.hpp"

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;
using test_support::blocks_until;
using test_support::run;

constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

constexpr auto kNone = ReservationStatus::kNone;
constexpr auto kReserved = ReservationStatus::kReserved;
constexpr auto kPurchased = ReservationStatus::kPurchased;

class UserStatusDatabaseTest : public LimitedItemDatabaseTest {
 protected:
  // user_id の状態を変えて確定し、Error の code を返す。変えられれば空。
  // Error のときも確定するので、途中まで書いていれば残る。
  std::string change(
    std::int64_t user_id,
    const std::vector<UserStatus>& items,
    sim::Clock::TimePoint now = kStart
  ) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    EXPECT_EQ(lock_stocks(*transaction, items), std::nullopt);
    const std::optional<http::Error> error =
      change_user_statuses(*transaction, user_id, items, now);
    transaction->commit();
    return error ? error->code : "";
  }

  // 応答の形にした、予約済みか購入済みのもの。
  nlohmann::json items_of(std::int64_t user_id) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    nlohmann::json items = nlohmann::json::array();
    for (const UserStatus& item : read_user_statuses(*transaction, user_id)) {
      items.push_back(to_json(item));
    }
    return items;
  }

  // GET の API が返す、限定アイテム id の数と kUser の状態。
  struct State {
    std::int32_t reserved_count;
    std::int32_t sold_count;
    std::string my_status;
    bool operator==(const State&) const = default;
  };
  State state(std::int64_t id) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    const auto status = std::get<Status>(read_status(*transaction, id, kUser));
    return {
      .reserved_count = status.item.reserved_count,
      .sold_count = status.item.sold_count,
      .my_status = status.my_status
    };
  }

  // 予約と在庫の、すべての行。
  std::string rows() {
    return run(
             *connection_,
             "SELECT string_agg(line, chr(10) ORDER BY line) FROM ("
             "SELECT 'reservations ' || t::text AS line "
             "FROM limited_item_reservations AS t "
             "UNION ALL SELECT 'stocks ' || t::text "
             "FROM limited_item_stocks AS t) AS lines"
    )
      .rows.at(0)
      .at(0)
      .get<std::string>();
  }

  void set_stock_total(std::int64_t id, std::int32_t stock_total) {
    run(
      *connection_,
      "UPDATE limited_item_stocks SET stock_total = $2 "
      "WHERE limited_item_id = $1",
      {id, stock_total}
    );
  }
};

// どの状態からどの状態に変えても、数が合うか
TEST_F(UserStatusDatabaseTest, KeepsCountsInEveryChange) {
  // ほかのユーザーの分は、残る
  ASSERT_EQ(change(kOther, {{1, kPurchased}}), "");
  const std::map<ReservationStatus, State> expected{
    {kNone, {1, 1, "none"}},
    {kReserved, {2, 1, "reserved"}},
    {kPurchased, {2, 2, "purchased"}}
  };
  for (const auto& [from, before] : expected) {
    for (const auto& [to, after] : expected) {
      SCOPED_TRACE(before.my_status + " -> " + after.my_status);
      ASSERT_EQ(change(kUser, {{1, from}}), "");
      EXPECT_TRUE(state(1) == before);
      ASSERT_EQ(change(kUser, {{1, to}}), "");
      EXPECT_TRUE(state(1) == after);
    }
  }
  EXPECT_TRUE(state(2) == (State{0, 0, "none"}));
}

TEST_F(UserStatusDatabaseTest, WritesTimeOnlyForNewReservationAndPurchase) {
  const auto times = [this] {
    const db::Result result = run(
      *connection_,
      "SELECT reserved_at, purchased_at FROM limited_item_reservations"
    );
    const db::Row& row = result.rows.at(0);
    return std::pair(
      row.at(0).get<db::Timestamp>(), row.at(1).get_optional<db::Timestamp>()
    );
  };
  const auto expect_times = [&](std::optional<db::Timestamp> purchased_at) {
    EXPECT_TRUE(times().first == db::Timestamp(kStart));
    EXPECT_TRUE(times().second == purchased_at);
  };
  ASSERT_EQ(change(kUser, {{1, kReserved}}, kStart), "");
  expect_times(std::nullopt);
  ASSERT_EQ(change(kUser, {{1, kPurchased}}, kStart + 1h), "");
  expect_times(kStart + 1h);
  // 同じ状態なら、変えない
  ASSERT_EQ(change(kUser, {{1, kPurchased}}, kStart + 2h), "");
  expect_times(kStart + 1h);
  ASSERT_EQ(change(kUser, {{1, kReserved}}, kStart + 3h), "");
  expect_times(std::nullopt);
}

TEST_F(UserStatusDatabaseTest, ReadsOnlyItemsOfUserInOrderOfId) {
  ASSERT_EQ(change(kUser, {{2, kReserved}, {1, kPurchased}}), "");
  ASSERT_EQ(change(kOther, {{2, kPurchased}}), "");
  EXPECT_EQ(
    items_of(kUser), nlohmann::json::array(
                       {{{"limited_item_id", 1}, {"status", "purchased"}},
                        {{"limited_item_id", 2}, {"status", "reserved"}}}
                     )
  );
  // 書かなかった 1 は変えない
  ASSERT_EQ(change(kUser, {{2, kNone}}), "");
  EXPECT_EQ(
    items_of(kUser),
    nlohmann::json::array({{{"limited_item_id", 1}, {"status", "purchased"}}})
  );
}

TEST_F(UserStatusDatabaseTest, RejectsReservationOverStockWithoutChange) {
  ASSERT_EQ(change(kUser, {{2, kReserved}}), "");
  ASSERT_EQ(change(kOther, {{1, kReserved}}), "");
  set_stock_total(1, 1);
  set_stock_total(2, 1);
  for (const ReservationStatus status : {kReserved, kPurchased}) {
    const std::string before = rows();
    // 変えられる 2 も、変えない
    EXPECT_EQ(change(kUser, {{2, kPurchased}, {1, status}}), "out_of_stock");
    EXPECT_EQ(rows(), before);
  }
  // 予約数が増えなければ、残りがなくても変えられる
  EXPECT_EQ(change(kUser, {{2, kPurchased}, {1, kNone}}), "");
  EXPECT_TRUE(state(2) == (State{1, 1, "purchased"}));
}

TEST_F(UserStatusDatabaseTest, FindsMissingItem) {
  const std::unique_ptr<db::Transaction> transaction = connection_->begin();
  EXPECT_EQ(lock_stocks(*transaction, {{3, kNone}, {1, kNone}}), 3);
  EXPECT_EQ(lock_stocks(*transaction, {}), std::nullopt);
}

// 1 を待っている間に、2 を先に取っていないか。
// 先に取ると、1、2 の順に取る処理とデッドロックする
TEST_F(UserStatusDatabaseTest, LocksItemsInOrderOfId) {
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  add_reservation(*holder, 1, kOther);
  EXPECT_TRUE(blocks_until(
    [](db::Transaction& transaction) {
      EXPECT_EQ(
        lock_stocks(transaction, {{2, kNone}, {1, kNone}}), std::nullopt
      );
    },
    [&] {
      EXPECT_NO_THROW(holder->execute(
        "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = 2 "
        "FOR UPDATE NOWAIT",
        {}
      ));
      holder->commit();
    }
  ));
}

// 在庫の判定に、待っている間に確定した予約数を使うか
TEST_F(UserStatusDatabaseTest, UsesCountCommittedWhileWaiting) {
  set_stock_total(1, 1);
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  add_reservation(*holder, 1, kOther);
  std::string code;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      const std::vector<UserStatus> items{{1, kReserved}};
      EXPECT_EQ(lock_stocks(transaction, items), std::nullopt);
      if (const std::optional<http::Error> error =
            change_user_statuses(transaction, kUser, items, kStart)) {
        code = error->code;
      }
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(code, "out_of_stock");
  EXPECT_TRUE(state(1) == (State{1, 0, "none"}));
}

}  // namespace
}  // namespace ghost::limited_item
