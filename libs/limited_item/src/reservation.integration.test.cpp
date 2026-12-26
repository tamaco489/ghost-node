#include "ghost/limited_item/reservation.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>

#include "ghost/db/error.hpp"
#include "ghost/test_support/code_of.hpp"
#include "ghost/test_support/database.hpp"
#include "test_database.hpp"

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;
using test_support::blocks_until;
using test_support::code_of;
using test_support::connect;
using test_support::run;
using ReserveResult = std::variant<Reservation, http::Error>;

class AdjustedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return time; }

  TimePoint time = kStart + 1ms;
};

class ReservationDatabaseTest : public LimitedItemDatabaseTest {
 protected:
  // 予約して確定する。
  ReserveResult reserve_item(
    std::int64_t id,
    std::int64_t user_id,
    const std::function<void()>& wait_in_lock = [] {}
  ) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    std::variant<Reservation, http::Error> result =
      reserve(*transaction, id, user_id, clock_, wait_in_lock);
    transaction->commit();
    return result;
  }

  std::int32_t reserved_count(std::int64_t id) {
    return run(
             *connection_,
             "SELECT reserved_count FROM limited_item_stocks "
             "WHERE limited_item_id = $1",
             {id}
    )
      .rows.at(0)
      .at(0)
      .get<std::int32_t>();
  }

  void set_stock_total(std::int32_t stock_total) {
    run(
      *connection_,
      "UPDATE limited_item_stocks SET stock_total = $1 "
      "WHERE limited_item_id = 1",
      {stock_total}
    );
  }

  // 1 の予約の行の数と予約数が、どちらも count か。
  void expect_reservations(std::int32_t count) {
    EXPECT_EQ(count_reservations(1), count);
    EXPECT_EQ(reserved_count(1), count);
  }

  AdjustedClock clock_;
};

TEST_F(ReservationDatabaseTest, AddsReservationAndCount) {
  const ReserveResult result = reserve_item(1, 7);
  const auto& reservation = std::get<Reservation>(result);
  EXPECT_EQ(reservation.limited_item_id, 1);
  EXPECT_TRUE(reservation.reserved_at == clock_.time);

  const db::Result saved = run(
    *connection_,
    "SELECT id, limited_item_id, user_id, reserved_at, purchased_at "
    "FROM limited_item_reservations"
  );
  ASSERT_EQ(saved.rows.size(), 1);
  const db::Row& row = saved.rows.at(0);
  EXPECT_EQ(row.at(0).get<std::int64_t>(), reservation.id);
  EXPECT_EQ(row.at(1).get<std::int64_t>(), 1);
  EXPECT_EQ(row.at(2).get<std::int64_t>(), 7);
  EXPECT_TRUE(row.at(3).get<db::Timestamp>() == clock_.time);
  EXPECT_TRUE(row.at(4).is_null());
  EXPECT_EQ(reserved_count(1), 1);
  EXPECT_EQ(reserved_count(2), 0);
}

TEST_F(ReservationDatabaseTest, AcceptsFromStartUntilJustBeforeEnd) {
  clock_.time = kStart - 1ms;
  EXPECT_EQ(code_of(reserve_item(1, 1)), "not_on_sale");
  clock_.time = kEnd;
  EXPECT_EQ(code_of(reserve_item(1, 1)), "not_on_sale");
  expect_reservations(0);
  clock_.time = kStart;
  EXPECT_EQ(code_of(reserve_item(1, 1)), "");
  clock_.time = kEnd - 1ms;
  EXPECT_EQ(code_of(reserve_item(1, 2)), "");
  expect_reservations(2);
}

TEST_F(ReservationDatabaseTest, RejectsWithoutChange) {
  EXPECT_EQ(code_of(reserve_item(3, 1)), "limited_item_not_found");
  set_stock_total(1);
  ASSERT_EQ(code_of(reserve_item(1, 1)), "");
  EXPECT_EQ(code_of(reserve_item(1, 2)), "out_of_stock");
  EXPECT_EQ(code_of(reserve_item(1, 1)), "already_reserved");
  run(
    *connection_, "UPDATE limited_item_reservations SET purchased_at = $1",
    {kStart}
  );
  run(
    *connection_, "UPDATE limited_item_stocks SET sold_count = reserved_count"
  );
  EXPECT_EQ(code_of(reserve_item(1, 1)), "already_reserved");
  expect_reservations(1);
  // ほかの限定アイテムの予約とは関係しない
  EXPECT_EQ(code_of(reserve_item(2, 1)), "");
}

TEST_F(ReservationDatabaseTest, HoldsLockWhileWaitingAndThenReadsClock) {
  const std::unique_ptr<db::Connection> other = connect();
  std::string sqlstate;
  const ReserveResult result = reserve_item(1, 1, [&] {
    const std::unique_ptr<db::Transaction> transaction = other->begin();
    try {
      transaction->execute(
        "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = 1 "
        "FOR UPDATE NOWAIT",
        {}
      );
    } catch (const db::Error& error) {
      sqlstate = error.sqlstate();
    }
    // 待つ間に、販売が終わる
    clock_.time = kEnd;
  });
  // lock_not_available
  EXPECT_EQ(sqlstate, "55P03");
  EXPECT_EQ(code_of(result), "not_on_sale");
}

// ロックを待つ間に確定した予約を、在庫にも、二重の予約の判定にも使うか
TEST_F(ReservationDatabaseTest, SeesReservationCommittedWhileWaitingForLock) {
  set_stock_total(1);
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  add_reservation(*holder, 1, 1);
  std::string same_user;
  std::string other_user;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      same_user = code_of(reserve(transaction, 1, 1, clock_, [] {}));
      other_user = code_of(reserve(transaction, 1, 2, clock_, [] {}));
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(same_user, "already_reserved");
  EXPECT_EQ(other_user, "out_of_stock");
  expect_reservations(1);
}

// 在庫の行をロックしない処理が足した予約とぶつかっても、例外にならないか
TEST_F(ReservationDatabaseTest, ReportsUniqueConflictAsAlreadyReserved) {
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  holder->execute(
    "INSERT INTO limited_item_reservations "
    "(limited_item_id, user_id, reserved_at) VALUES (1, 1, $1)",
    {kStart}
  );
  std::string code;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      code = code_of(reserve(transaction, 1, 1, clock_, [] {}));
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(code, "already_reserved");
  EXPECT_EQ(count_reservations(1), 1);
  EXPECT_EQ(reserved_count(1), 0);
}

TEST_F(ReservationDatabaseTest, HandlesRequest) {
  run(*connection_, "TRUNCATE users");
  run(
    *connection_,
    "INSERT INTO users (id, name, level, created_at, "
    "access_token_expires_at, refresh_token_expires_at) "
    "VALUES (1, 'a', 1, $1, $2, $2)",
    {kStart, kEnd}
  );
  const auto post = [this] {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {{"Authorization", "Bearer user-1"}};
    exchange->parameters = {{"limited_item_id", "1"}};
    const server::Step first = reservation_handler(clock_)(exchange);
    const server::Step last =
      std::get<server::Offload>(first.action).work(*connection_)();
    return std::get<http::Response>(last.action);
  };
  const http::Response created = post();
  EXPECT_EQ(created.status, 201);
  EXPECT_EQ(
    nlohmann::json::parse(created.body)["reserved_at"],
    "2026-01-01T00:00:00.001Z"
  );
  expect_reservations(1);
  EXPECT_EQ(post().status, 409);
  expect_reservations(1);
}

}  // namespace
}  // namespace ghost::limited_item
