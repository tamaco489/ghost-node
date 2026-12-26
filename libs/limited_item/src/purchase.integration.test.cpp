#include "ghost/limited_item/purchase.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>

#include "ghost/db/error.hpp"
#include "ghost/test_support/code_of.hpp"
#include "ghost/test_support/database.hpp"
#include "ghost/test_support/steps.hpp"
#include "test_database.hpp"

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;
using test_support::blocks_until;
using test_support::code_of;
using test_support::connect;
using test_support::run;
using test_support::run_steps;
using PurchaseResult = std::variant<Purchase, http::Error>;

constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

class AdjustedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return time; }

  TimePoint time = kStart + 1ms;
};

std::string code_of(const http::Response& response) {
  return nlohmann::json::parse(response.body)
    .at("error")
    .at("code")
    .get<std::string>();
}

// SQL の失敗の SQLSTATE。成功すれば空。
std::string sqlstate_of(db::Connection& connection, const std::string& sql) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  try {
    transaction->execute(sql, {});
  } catch (const db::Error& error) {
    return std::string(error.sqlstate());
  }
  return "";
}

class PurchaseDatabaseTest : public LimitedItemDatabaseTest {
 protected:
  // kUser と kOther に、有償 250、無償 5、コイン 7 を持たせる。
  // 限定アイテム 1 の価格は 100
  void SetUp() override {
    LimitedItemDatabaseTest::SetUp();
    run(
      *connection_,
      "TRUNCATE users, wallets, inventories, histories, idempotency_keys"
    );
    for (const std::int64_t id : {kUser, kOther}) {
      run(
        *connection_,
        "INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES ($1, 'test', 1, $2, $3, $3)",
        {id, kStart, kEnd + 24h}
      );
      run(
        *connection_,
        "INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
        "VALUES ($1, 250, 5, 7)",
        {id}
      );
    }
  }

  void reserve_item(std::int64_t id) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    add_reservation(*transaction, id, kUser);
    transaction->commit();
  }

  // kUser が買い、確定する。
  PurchaseResult buy(
    std::int64_t id,
    const std::function<void()>& wait_in_lock = [] {}
  ) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    std::variant<Purchase, http::Error> result =
      purchase(*transaction, items_, id, kUser, clock_, wait_in_lock);
    transaction->commit();
    return result;
  }

  void set_paid_gems(std::int64_t paid_gems) {
    run(
      *connection_, "UPDATE wallets SET paid_gems = $1 WHERE user_id = $2",
      {paid_gems, kUser}
    );
  }

  std::int64_t integer(const std::string& sql) {
    return run(*connection_, sql).rows.at(0).at(0).get<std::int64_t>();
  }

  // 購入で変わる表の、すべての行。
  std::string state() {
    return run(
             *connection_,
             "SELECT string_agg(line, chr(10) ORDER BY line) FROM ("
             "SELECT 'wallets ' || t::text AS line FROM wallets AS t "
             "UNION ALL SELECT 'inventories ' || t::text "
             "FROM inventories AS t "
             "UNION ALL SELECT 'histories ' || t::text FROM histories AS t "
             "UNION ALL SELECT 'reservations ' || t::text "
             "FROM limited_item_reservations AS t "
             "UNION ALL SELECT 'stocks ' || t::text "
             "FROM limited_item_stocks AS t) AS lines"
    )
      .rows.at(0)
      .at(0)
      .get<std::string>();
  }

  // 処理を最後まで進める。遅延は注入しない。
  http::Response post(
    const std::string& id,
    const std::optional<std::string>& key = std::nullopt
  ) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.method = "POST";
    exchange->request.path = "/v1/limited-items/" + id + "/purchases";
    exchange->request.headers = {
      {"Authorization", "Bearer user-" + std::to_string(kUser)}
    };
    if (key) {
      exchange->request.headers.push_back({"Idempotency-Key", *key});
    }
    exchange->parameters = {{"limited_item_id", id}};
    exchange->pattern = "/v1/limited-items/{limited_item_id}/purchases";
    return run_steps(purchase_handler(items_, clock_)(exchange), *connection_);
  }

  AdjustedClock clock_;
  const master::Items items_ = make_items();

 private:
  master::Items make_items() {
    run(*connection_, "TRUNCATE items");
    run(
      *connection_,
      "INSERT INTO items "
      "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
      "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
      "(1002, '鋼の剣', 'weapon', 4, 1, NULL)"
    );
    return master::Items(*connection_);
  }
};

TEST_F(PurchaseDatabaseTest, WritesEverythingOfOnePurchase) {
  reserve_item(1);
  reserve_item(2);
  const PurchaseResult result = buy(1);
  const auto& purchased = std::get<Purchase>(result);
  EXPECT_EQ(purchased.limited_item_id, 1);
  EXPECT_EQ(purchased.item.item_id, 1001);
  EXPECT_EQ(purchased.item.quantity, 1);
  EXPECT_TRUE(purchased.item.acquired_at == clock_.time);
  EXPECT_EQ(purchased.wallet.paid_gems, 150);
  EXPECT_EQ(purchased.wallet.free_gems, 5);
  EXPECT_EQ(purchased.wallet.coins, 7);

  const db::Result wallets = run(
    *connection_,
    "SELECT paid_gems, free_gems, coins FROM wallets ORDER BY user_id"
  );
  EXPECT_EQ(wallets.rows.at(0).at(0).get<std::int64_t>(), 250);
  EXPECT_EQ(wallets.rows.at(1).at(0).get<std::int64_t>(), 150);
  EXPECT_EQ(wallets.rows.at(1).at(1).get<std::int64_t>(), 5);
  EXPECT_EQ(wallets.rows.at(1).at(2).get<std::int64_t>(), 7);

  const db::Result slots =
    run(*connection_, "SELECT item_uid, user_id, item_id FROM inventories");
  ASSERT_EQ(slots.rows.size(), 1);
  EXPECT_EQ(
    slots.rows.at(0).at(0).get<std::int64_t>(), purchased.item.item_uid
  );
  EXPECT_EQ(slots.rows.at(0).at(1).get<std::int64_t>(), kUser);
  EXPECT_EQ(slots.rows.at(0).at(2).get<std::int64_t>(), 1001);

  const db::Result histories = run(
    *connection_, "SELECT user_id, type, summary, created_at FROM histories"
  );
  ASSERT_EQ(histories.rows.size(), 1);
  const db::Row& history = histories.rows.at(0);
  EXPECT_EQ(history.at(0).get<std::int64_t>(), kUser);
  EXPECT_EQ(history.at(1).get<std::string>(), "limited_item_purchase");
  EXPECT_EQ(history.at(2).get<std::string>(), "限定アイテム 1 を購入した");
  EXPECT_TRUE(history.at(3).get<db::Timestamp>() == clock_.time);

  const db::Result reservations = run(
    *connection_,
    "SELECT purchased_at FROM limited_item_reservations "
    "ORDER BY limited_item_id"
  );
  EXPECT_TRUE(
    reservations.rows.at(0).at(0).get<db::Timestamp>() == clock_.time
  );
  EXPECT_TRUE(reservations.rows.at(1).at(0).is_null());
  const db::Result stocks = run(
    *connection_,
    "SELECT reserved_count, sold_count FROM limited_item_stocks "
    "ORDER BY limited_item_id"
  );
  EXPECT_EQ(stocks.rows.at(0).at(0).get<std::int32_t>(), 1);
  EXPECT_EQ(stocks.rows.at(0).at(1).get<std::int32_t>(), 1);
  EXPECT_EQ(stocks.rows.at(1).at(1).get<std::int32_t>(), 0);
}

TEST_F(PurchaseDatabaseTest, AcceptsFromStartUntilJustBeforeEnd) {
  reserve_item(1);
  reserve_item(2);
  set_paid_gems(300);
  clock_.time = kStart - 1ms;
  EXPECT_EQ(code_of(buy(1)), "not_on_sale");
  clock_.time = kEnd;
  EXPECT_EQ(code_of(buy(1)), "not_on_sale");
  clock_.time = kStart;
  EXPECT_EQ(code_of(buy(1)), "");
  clock_.time = kEnd - 1ms;
  // 残りのジェムが、価格とちょうど同じ
  EXPECT_EQ(code_of(buy(2)), "");
  EXPECT_EQ(
    integer(
      "SELECT paid_gems FROM wallets WHERE user_id = " + std::to_string(kUser)
    ),
    0
  );
}

TEST_F(PurchaseDatabaseTest, RejectsWithoutChange) {
  const auto expect_rejected =
    [this](std::int64_t id, const std::string& code) {
      SCOPED_TRACE(code);
      const std::string before = state();
      EXPECT_EQ(code_of(buy(id)), code);
      EXPECT_EQ(state(), before);
    };
  expect_rejected(3, "limited_item_not_found");
  // ほかの限定アイテムと、ほかのユーザーの予約では買えない
  reserve_item(2);
  {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    add_reservation(*transaction, 1, kOther);
    transaction->commit();
  }
  expect_rejected(1, "not_reserved");
  reserve_item(1);
  set_paid_gems(99);
  expect_rejected(1, "insufficient_gems");
  set_paid_gems(250);
  ASSERT_EQ(code_of(buy(1)), "");
  expect_rejected(1, "already_purchased");
}

TEST_F(PurchaseDatabaseTest, HoldsOnlyStockLockWhileWaitingThenReadsClock) {
  reserve_item(1);
  const std::unique_ptr<db::Connection> other = connect();
  std::string stock;
  std::string user = "確かめていない";
  const PurchaseResult result = buy(1, [&] {
    stock = sqlstate_of(
      *other,
      "SELECT 1 FROM limited_item_stocks "
      "WHERE limited_item_id = 1 FOR UPDATE NOWAIT"
    );
    user = sqlstate_of(*other, "SELECT 1 FROM users FOR UPDATE NOWAIT");
    // 待つ間に、販売が終わる
    clock_.time = kEnd;
  });
  // lock_not_available
  EXPECT_EQ(stock, "55P03");
  EXPECT_EQ(user, "");
  EXPECT_EQ(code_of(result), "not_on_sale");
}

// ロックを待つ間に確定した購入を、二重の購入の判定に使うか
TEST_F(PurchaseDatabaseTest, SeesPurchaseCommittedWhileWaitingForStock) {
  reserve_item(1);
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  ASSERT_EQ(code_of(purchase(*holder, items_, 1, kUser, clock_, [] {})), "");
  std::string code;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      code = code_of(purchase(transaction, items_, 1, kUser, clock_, [] {}));
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(code, "already_purchased");
  EXPECT_EQ(integer("SELECT count(*) FROM inventories"), 1);
  EXPECT_EQ(
    integer(
      "SELECT sold_count::bigint FROM limited_item_stocks "
      "WHERE limited_item_id = 1"
    ),
    1
  );
}

// ユーザーの行を持つ処理が減らした残高で、足りるかを確かめるか
TEST_F(PurchaseDatabaseTest, SeesBalanceCommittedWhileWaitingForUser) {
  reserve_item(1);
  const std::unique_ptr<db::Transaction> holder = connection_->begin();
  holder->execute("SELECT 1 FROM users WHERE id = $1 FOR UPDATE", {kUser});
  holder->execute(
    "UPDATE wallets SET paid_gems = 99 WHERE user_id = $1", {kUser}
  );
  std::string code;
  EXPECT_TRUE(blocks_until(
    [&](db::Transaction& transaction) {
      code = code_of(purchase(transaction, items_, 1, kUser, clock_, [] {}));
    },
    [&] { holder->commit(); }
  ));
  EXPECT_EQ(code, "insufficient_gems");
}

TEST_F(PurchaseDatabaseTest, ReplaysFirstResponseForSameKey) {
  reserve_item(1);
  reserve_item(2);
  const http::Response first = post("1", "k");
  ASSERT_EQ(first.status, 200) << first.body;
  const std::string after = state();

  const http::Response again = post("1", "k");
  EXPECT_EQ(again.status, 200);
  EXPECT_EQ(again.body, first.body);
  const http::Response other_item = post("2", "k");
  EXPECT_EQ(other_item.status, 422);
  EXPECT_EQ(code_of(other_item), "idempotency_key_mismatch");
  // キーがないか違えば、新しい購入になる
  EXPECT_EQ(code_of(post("1")), "already_purchased");
  EXPECT_EQ(code_of(post("1", "other")), "already_purchased");
  EXPECT_EQ(state(), after);
  EXPECT_EQ(integer("SELECT count(*) FROM idempotency_keys"), 1);
}

TEST_F(PurchaseDatabaseTest, RejectedKeyCanBeUsedAgain) {
  const http::Response rejected = post("1", "k");
  EXPECT_EQ(rejected.status, 409);
  EXPECT_EQ(code_of(rejected), "not_reserved");
  EXPECT_EQ(integer("SELECT count(*) FROM idempotency_keys"), 0);
  reserve_item(1);
  EXPECT_EQ(post("1", "k").status, 200);
}

TEST_F(PurchaseDatabaseTest, HandlesRequestWithoutKey) {
  reserve_item(1);
  EXPECT_EQ(post("1").status, 200);
  EXPECT_EQ(code_of(post("1")), "already_purchased");
  EXPECT_EQ(integer("SELECT count(*) FROM inventories"), 1);
  EXPECT_EQ(integer("SELECT count(*) FROM idempotency_keys"), 0);
}

}  // namespace
}  // namespace ghost::limited_item
