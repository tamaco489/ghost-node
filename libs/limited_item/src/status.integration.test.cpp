#include "ghost/limited_item/status.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <variant>

#include "ghost/limited_item/stock.hpp"
#include "ghost/test_support/database.hpp"
#include "test_database.hpp"

namespace ghost::limited_item {
namespace {

using test_support::connect;
using test_support::run;

class StatusDatabaseTest : public LimitedItemDatabaseTest {
 protected:
  void reserve(std::int64_t id, std::int64_t user_id) {
    const auto transaction = connection_->begin();
    add_reservation(*transaction, id, user_id);
    transaction->commit();
  }

  static nlohmann::json read(db::Connection& connection, std::int64_t id,
                             std::int64_t user_id) {
    const auto transaction = connection.begin();
    const auto status =
        std::get<Status>(read_status(*transaction, id, user_id));
    return to_json(status.item, status.my_status);
  }
  nlohmann::json read(std::int64_t id, std::int64_t user_id) {
    return read(*connection_, id, user_id);
  }
};

TEST_F(StatusDatabaseTest, ReturnsCountsAndStatusOfUser) {
  nlohmann::json expected = {{"id", 1},
                             {"item_id", 1001},
                             {"price_paid_gems", 100},
                             {"stock_total", 10},
                             {"reserved_count", 0},
                             {"sold_count", 0},
                             {"remaining", 10},
                             {"sale_starts_at", "2026-01-01T00:00:00.000Z"},
                             {"sale_ends_at", "2027-01-01T00:00:00.000Z"},
                             {"my_status", "none"}};
  EXPECT_EQ(read(1, 7), expected);

  reserve(1, 7);
  reserve(1, 8);
  expected.update({{"reserved_count", 2}, {"remaining", 8}});
  // ほかのユーザーの予約は、数だけに入る
  EXPECT_EQ(read(1, 9), expected);
  expected["my_status"] = "reserved";
  EXPECT_EQ(read(1, 7), expected);

  run(*connection_,
      "UPDATE limited_item_reservations SET purchased_at = $1 "
      "WHERE user_id = 8",
      {kStart});
  run(*connection_,
      "UPDATE limited_item_stocks SET sold_count = 1 "
      "WHERE limited_item_id = 1");
  // 購入済みの分は、残りから 2 回は引かない
  expected["sold_count"] = 1;
  EXPECT_EQ(read(1, 7), expected);
  expected["my_status"] = "purchased";
  EXPECT_EQ(read(1, 8), expected);

  // ほかの限定アイテムの予約とは関係しない
  const auto other = read(2, 7);
  EXPECT_EQ(other["item_id"], 1002);
  EXPECT_EQ(other["reserved_count"], 0);
  EXPECT_EQ(other["my_status"], "none");
}

TEST_F(StatusDatabaseTest, ReturnsChangedValuesInsteadOfInitialValues) {
  const auto transaction = connection_->begin();
  const auto changed =
      change_stock(*transaction, 1,
                   {.stock_total = 5,
                    .price_paid_gems = 1,
                    .sale_starts_at = kEnd,
                    .sale_ends_at = kEnd + std::chrono::seconds{20}});
  transaction->commit();
  EXPECT_EQ(read(1, 7), to_json(std::get<LimitedItem>(changed), "none"));
}

TEST_F(StatusDatabaseTest, RejectsUnknownItem) {
  const auto transaction = connection_->begin();
  const auto result = read_status(*transaction, 3, 7);
  const auto* error = std::get_if<http::Error>(&result);
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->status, 404);
  EXPECT_EQ(error->code, "limited_item_not_found");
}

// ロックを待つと、lock_timeout の例外で失敗する
TEST_F(StatusDatabaseTest, ReturnsCommittedValuesWhileReservationHoldsLock) {
  const auto before = read(1, 7);
  const auto holder = connection_->begin();
  add_reservation(*holder, 1, 7);
  const auto other = connect();
  EXPECT_EQ(read(*other, 1, 7), before);
  holder->commit();
  EXPECT_EQ(read(*other, 1, 7)["my_status"], "reserved");
}

}  // namespace
}  // namespace ghost::limited_item
