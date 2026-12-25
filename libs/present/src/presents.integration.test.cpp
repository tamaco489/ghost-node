#include "ghost/present/presents.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <future>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/auth.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/present/present_list.hpp"
#include "ghost/present/receive_all.hpp"
#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::present {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};
constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

constexpr std::int64_t kSword = 1001;
constexpr std::int64_t kPotion = 4001;
constexpr std::int64_t kStone = 3001;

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

NewPresent coins(std::int64_t quantity) {
  return {.reward = {.type = RewardType::kCoins,
                     .item_id = std::nullopt,
                     .quantity = quantity},
          .message = "test",
          .created_at = std::nullopt,
          .expires_at = std::nullopt};
}

// 番号と個数は桁が違い、取り違えるとアイテムが見つからない
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
NewPresent item(std::int64_t item_id, std::int64_t quantity) {
  NewPresent present = coins(quantity);
  present.reward.type = RewardType::kItem;
  present.reward.item_id = item_id;
  return present;
}

nlohmann::json reward(const std::string& type, const nlohmann::json& item_id,
                      std::int64_t quantity) {
  return {{"type", type}, {"item_id", item_id}, {"quantity", quantity}};
}

class PresentsDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    run("TRUNCATE users, wallets, inventories, presents", {});
    for (const std::int64_t id : {kUser, kOther}) {
      run("INSERT INTO users (id, name, level, created_at, "
          "access_token_expires_at, refresh_token_expires_at) "
          "VALUES ($1, 'test', 1, $2, $3, $3)",
          {id, kNow, kNow + 24h});
      run("INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
          "VALUES ($1, 1, 2, 3)",
          {id});
    }
    clock_.set_fixed(kNow);
  }

  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  void set_presents(const std::vector<NewPresent>& presents,
                    std::int64_t user_id = kUser) {
    const auto transaction = connection_->begin();
    replace_presents(*transaction, user_id, presents, kNow);
    transaction->commit();
  }

  void set_slots(const std::vector<inventory::NewSlot>& slots) {
    const auto transaction = connection_->begin();
    inventory::replace_slots(*transaction, kUser, slots, kNow - 1h);
    transaction->commit();
  }

  // 枠のアイテムと数。item_id、item_uid の昇順に並べる
  std::vector<std::pair<std::int64_t, std::int32_t>> slots() {
    std::vector<std::pair<std::int64_t, std::int32_t>> slots;
    for (const auto& slot :
         inventory::read_slots(*connection_->begin(), kUser)) {
      slots.emplace_back(slot.item_id, slot.quantity);
    }
    return slots;
  }

  wallet::Balance balance(std::int64_t user_id = kUser) {
    return wallet::read_balance(*connection_->begin(), user_id);
  }

  std::size_t unreceived(std::int64_t user_id = kUser) {
    return read_unreceived(*connection_->begin(), user_id).size();
  }

  static server::ExchangePtr make_exchange(const std::string& query = "") {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.query = query;
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(kUser)}};
    return exchange;
  }

  // 応答が出るまで進める。遅延は待たない。
  static http::Response finish(server::Step step, db::Connection& connection) {
    while (true) {
      if (auto* offload = std::get_if<server::Offload>(&step.action)) {
        step = offload->work(connection)();
      } else if (auto* wait = std::get_if<server::Wait>(&step.action)) {
        step = wait->next();
      } else {
        return std::get<http::Response>(step.action);
      }
    }
  }

  nlohmann::json receive(db::Connection& connection) {
    const http::Response response = finish(
        receive_all_handler(items_, clock_)(make_exchange()), connection);
    EXPECT_EQ(response.status, 200) << response.body;
    return nlohmann::json::parse(response.body);
  }
  nlohmann::json receive() { return receive(*connection_); }

  nlohmann::json list(const std::string& query) {
    const http::Response response = finish(
        present_list_handler(clock_)(make_exchange(query)), *connection_);
    EXPECT_EQ(response.status, 200) << response.body;
    return nlohmann::json::parse(response.body);
  }

  const sim::SystemClock system_clock_;
  sim::AdjustableClock clock_{system_clock_};
  std::unique_ptr<db::Connection> connection_ = connect();
  const master::Items items_ = make_items();

 private:
  master::Items make_items() {
    run("TRUNCATE items", {});
    run("INSERT INTO items "
        "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
        "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
        "(3001, '鉄鉱石', 'material', 1, 99, NULL), "
        "(4001, '水薬', 'consumable', 1, 99, 10)",
        {});
    return master::Items(*connection_);
  }
};

TEST_F(PresentsDatabaseTest, ListsNewestFirstWithoutExpired) {
  NewPresent old = coins(1);
  old.created_at = kNow - 1s;
  NewPresent expired = coins(2);
  expired.expires_at = kNow;
  NewPresent almost = item(kPotion, 3);
  almost.expires_at = kNow + 1ms;
  // 同じ時刻なら、あとに入れたほうが先になる
  set_presents({coins(4), old, expired, almost});
  set_presents({coins(5)}, kOther);

  const auto body = list("");
  ASSERT_EQ(body["data"].size(), 3U) << body;
  EXPECT_EQ(body["pagination"]["total_count"], 3);
  auto first = body["data"][0];
  EXPECT_TRUE(first["id"].is_number_integer());
  first.erase("id");
  EXPECT_EQ(first,
            nlohmann::json({{"reward", reward("item", kPotion, 3)},
                            {"message", "test"},
                            {"created_at", "2026-01-02T00:00:00.000Z"},
                            {"expires_at", "2026-01-02T00:00:00.001Z"}}));
  EXPECT_EQ(body["data"][1]["reward"], reward("coins", nullptr, 4));
  EXPECT_EQ(body["data"][1]["expires_at"], nullptr);
  EXPECT_EQ(body["data"][2]["reward"], reward("coins", nullptr, 1));

  EXPECT_EQ(list("page=2&page_size=2")["data"],
            nlohmann::json::array({body["data"][2]}));
  EXPECT_EQ(list("page=3&page_size=2")["data"], nlohmann::json::array());
  EXPECT_EQ(finish(present_list_handler(clock_)(make_exchange("page=0")),
                   *connection_)
                .status,
            400);
}

TEST_F(PresentsDatabaseTest, ReceivesEverythingOnce) {
  NewPresent gems = coins(7);
  gems.reward.type = RewardType::kFreeGems;
  set_presents({item(kPotion, 2), coins(1'000'000'000), item(kSword, 3), gems,
                coins(1'000'000'000), item(kPotion, 3), coins(1'000'000'000)});
  set_presents({coins(5)}, kOther);

  EXPECT_EQ(receive(),
            nlohmann::json(
                {{"received_count", 7},
                 {"remaining_count", 0},
                 {"rewards",
                  {reward("coins", nullptr, 3'000'000'000),
                   reward("free_gems", nullptr, 7), reward("item", kSword, 3),
                   reward("item", kPotion, 5)}}}));
  using Slots = std::vector<std::pair<std::int64_t, std::int32_t>>;
  EXPECT_EQ(slots(),
            (Slots{{kSword, 1}, {kSword, 1}, {kSword, 1}, {kPotion, 5}}));
  EXPECT_EQ(balance().paid_gems, 1);
  EXPECT_EQ(balance().free_gems, 9);
  EXPECT_EQ(balance().coins, 3'000'000'003);
  EXPECT_EQ(
      inventory::read_slots(*connection_->begin(), kUser).at(0).acquired_at,
      kNow);

  EXPECT_EQ(receive(), nlohmann::json({{"received_count", 0},
                                       {"remaining_count", 0},
                                       {"rewards", nlohmann::json::array()}}));
  EXPECT_EQ(balance().coins, 3'000'000'003);
  EXPECT_EQ(unreceived(kOther), 1U);
  EXPECT_EQ(balance(kOther).coins, 3);
}

TEST_F(PresentsDatabaseTest, DiscardsPartAboveMaxStack) {
  set_slots({{.item_id = kPotion, .quantity = 98},
             {.item_id = kStone, .quantity = 99}});
  set_presents({item(kPotion, 3), item(kStone, 1), item(kPotion, 3)});
  EXPECT_EQ(receive(),
            nlohmann::json({{"received_count", 3},
                            {"remaining_count", 0},
                            {"rewards", {reward("item", kPotion, 1)}}}));
  using Slots = std::vector<std::pair<std::int64_t, std::int32_t>>;
  EXPECT_EQ(slots(), (Slots{{kStone, 99}, {kPotion, 99}}));
  // すでにある枠の日時は変えない
  EXPECT_EQ(
      inventory::read_slots(*connection_->begin(), kUser).at(1).acquired_at,
      kNow - 1h);

  set_slots({});
  set_presents({item(kPotion, 1'000'000'000)});
  EXPECT_EQ(receive()["rewards"],
            nlohmann::json::array({reward("item", kPotion, 99)}));
  EXPECT_EQ(slots(), (Slots{{kPotion, 99}}));
}

TEST_F(PresentsDatabaseTest, ReceivesOldest100AtOnce) {
  // 最も新しい 1 件を、先に入れる
  std::vector<NewPresent> presents{coins(1'000'000)};
  presents.front().created_at = kNow + 1s;
  presents.insert(presents.end(), 100, coins(1));
  set_presents(presents);
  const auto first = receive();
  EXPECT_EQ(first["received_count"], 100);
  EXPECT_EQ(first["remaining_count"], 1);
  EXPECT_EQ(first["rewards"],
            nlohmann::json::array({reward("coins", nullptr, 100)}));

  // 同じ時刻なら、先に入れたほうが先になる
  presents.assign(100, coins(1));
  presents.push_back(coins(1'000'000));
  set_presents(presents);
  EXPECT_EQ(receive()["rewards"],
            nlohmann::json::array({reward("coins", nullptr, 100)}));
}

TEST_F(PresentsDatabaseTest, DoesNotReceiveExpired) {
  NewPresent expired = coins(10);
  expired.expires_at = kNow;
  NewPresent almost = coins(1);
  almost.expires_at = kNow + 1ms;
  set_presents({expired, almost});
  const auto received = receive();
  EXPECT_EQ(received["received_count"], 1);
  EXPECT_EQ(received["remaining_count"], 0);
  EXPECT_EQ(balance().coins, 4);
  EXPECT_EQ(unreceived(), 1U);
}

TEST_F(PresentsDatabaseTest, FailureKeepsEverything) {
  set_presents({coins(1), item(kPotion, 1), item(9999, 1)});
  EXPECT_THROW(receive(), std::runtime_error);
  EXPECT_EQ(unreceived(), 3U);
  EXPECT_EQ(balance().coins, 3);
  EXPECT_TRUE(slots().empty());

  // 受け取り済みにする所で失敗する
  set_presents({coins(1), item(kPotion, 1)});
  run("CREATE FUNCTION fail_change() RETURNS trigger LANGUAGE plpgsql AS "
      "'BEGIN RAISE EXCEPTION ''test''; END'",
      {});
  run("CREATE TRIGGER fail_change BEFORE UPDATE ON presents "
      "FOR EACH ROW EXECUTE FUNCTION fail_change()",
      {});
  EXPECT_THROW(receive(), std::exception);
  run("DROP TRIGGER fail_change ON presents", {});
  run("DROP FUNCTION fail_change()", {});
  EXPECT_EQ(unreceived(), 2U);
  EXPECT_EQ(balance().coins, 3);
  EXPECT_TRUE(slots().empty());
}

TEST_F(PresentsDatabaseTest, ChecksExpiryAfterWaitingForLock) {
  NewPresent expiring = coins(10);
  expiring.expires_at = kNow + 1s;
  set_presents({coins(1), expiring});
  const auto holder = connect();
  auto locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));
  const auto worker = connect();
  auto received =
      std::async(std::launch::async, [&] { return receive(*worker); });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  clock_.set_fixed(kNow + 1s);
  locked->commit();
  EXPECT_EQ(received.get()["received_count"], 1);
  EXPECT_EQ(balance().coins, 4);
}

TEST_F(PresentsDatabaseTest, ReturnsUnauthorizedWhenUserDisappears) {
  server::Step step = receive_all_handler(items_, clock_)(make_exchange());
  step = std::get<server::Offload>(step.action).work(*connection_)();
  run("DELETE FROM users WHERE id = $1", {kUser});
  EXPECT_EQ(finish(std::move(step), *connection_).status, 401);
}

TEST_F(PresentsDatabaseTest, GrantReturnsSlotsAfterChange) {
  const auto transaction = connection_->begin();
  const auto grant = [&](std::int64_t item_id, std::int64_t quantity) {
    return inventory::grant_item(*transaction, kUser, item_id,
                                 *items_.find(item_id), quantity, kNow);
  };
  const auto swords = grant(kSword, 2);
  EXPECT_EQ(swords.added, 2);
  ASSERT_EQ(swords.slots.size(), 2U);
  EXPECT_LT(swords.slots[0].item_uid, swords.slots[1].item_uid);

  const auto created = grant(kPotion, 98);
  EXPECT_EQ(created.added, 98);
  const auto full = grant(kPotion, 2);
  EXPECT_EQ(full.added, 1);
  ASSERT_EQ(full.slots.size(), 1U);
  EXPECT_EQ(full.slots[0].item_uid, created.slots.at(0).item_uid);
  EXPECT_EQ(full.slots[0].quantity, 99);
  const auto none = grant(kPotion, 1);
  EXPECT_EQ(none.added, 0);
  ASSERT_EQ(none.slots.size(), 1U);
  EXPECT_EQ(none.slots[0].quantity, 99);
  EXPECT_THROW(grant(kPotion, 0), std::invalid_argument);
}

}  // namespace
}  // namespace ghost::present
