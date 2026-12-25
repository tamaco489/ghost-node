#include "ghost/synthesis/synthesize.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <future>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/auth.hpp"
#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::synthesis {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};
constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

constexpr std::int64_t kSword = 1001;
constexpr std::int64_t kStone = 3001;
constexpr std::int64_t kGem = 3002;
constexpr std::int64_t kPotion = 4001;

// 必ず成功し、1 個ずつ別の枠になる剣を作る。石 10、宝石 2、コイン 100 を使う
constexpr std::int64_t kSwordRecipe = 1;
// 必ず成功し、重ねられる水薬を作る。石 1 だけを使う
constexpr std::int64_t kPotionRecipe = 2;
// 必ず失敗する。石 1、コイン 10 を使う
constexpr std::int64_t kFailingRecipe = 3;
// 半分の率で成功する。石 1、コイン 1 を使う
constexpr std::int64_t kHalfRecipe = 4;
// できるアイテムがマスターにない
constexpr std::int64_t kBrokenRecipe = 5;
// 必ず成功し、石 1 個から石 1 個を作る
constexpr std::int64_t kStoneRecipe = 6;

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

void expect_error(const http::Response& response, int status,
                  const std::string& code) {
  EXPECT_EQ(response.status, status) << response.body;
  EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"], code);
}

nlohmann::json quantity_of(const Consumed& consumed) {
  return {{"item_id", consumed.item_id}, {"quantity", consumed.quantity}};
}

class SynthesizeDatabaseTest : public ::testing::Test {
 protected:
  // 枠の番号、アイテム、数
  using SlotRow = std::tuple<std::int64_t, std::int64_t, std::int32_t>;

  // ユーザーの所持品、コイン、履歴の文
  struct State {
    std::vector<SlotRow> slots;
    std::int64_t coins;
    std::vector<std::string> summaries;

    bool operator==(const State&) const = default;
  };

  void SetUp() override {
    run("TRUNCATE users, wallets, inventories, histories RESTART IDENTITY", {});
    for (const std::int64_t id : {kUser, kOther}) {
      run("INSERT INTO users (id, name, level, created_at, "
          "access_token_expires_at, refresh_token_expires_at) "
          "VALUES ($1, 'test', 1, $2, $3, $3)",
          {id, kNow, kNow + 24h});
      run("INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
          "VALUES ($1, 1, 2, 1000)",
          {id});
    }
    // add_slot で決める番号と重ならないようにする
    run("ALTER TABLE inventories ALTER COLUMN item_uid RESTART WITH 100", {});
    clock_.set_fixed(kNow);
  }

  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  struct NewSlot {
    std::int64_t item_uid;
    std::int64_t item_id;
    std::int32_t quantity;
    sim::Clock::TimePoint acquired_at = kNow - 1h;
  };
  void add_slot(const NewSlot& slot, std::int64_t user_id = kUser) {
    run("INSERT INTO inventories "
        "(item_uid, user_id, item_id, quantity, acquired_at) "
        "VALUES ($1, $2, $3, $4, $5)",
        {slot.item_uid, user_id, slot.item_id, slot.quantity,
         slot.acquired_at});
  }

  State state(std::int64_t user_id = kUser) {
    const auto transaction = connection_->begin();
    State state{.slots = {},
                .coins = wallet::read_balance(*transaction, user_id).coins,
                .summaries = {}};
    for (const auto& slot : inventory::read_slots(*transaction, user_id)) {
      state.slots.emplace_back(slot.item_uid, slot.item_id, slot.quantity);
    }
    const db::Result histories = transaction->execute(
        "SELECT summary FROM histories WHERE user_id = $1 ORDER BY id",
        {user_id});
    for (const db::Row& row : histories.rows) {
      state.summaries.push_back(row.at(0).get<std::string>());
    }
    return state;
  }

  static server::ExchangePtr make_exchange(const std::string& body) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(kUser)}};
    exchange->request.body = body;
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

  http::Response single(std::int64_t recipe_id) {
    return finish(
        synthesis_handler(recipes_, items_, clock_, random_)(
            make_exchange(nlohmann::json({{"recipe_id", recipe_id}}).dump())),
        *connection_);
  }

  // レシピは定数で渡すので、回数と取り違えにくい
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  http::Response bulk(std::int64_t recipe_id, int count,
                      db::Connection& connection) {
    return finish(
        bulk_synthesis_handler(recipes_, items_, clock_, random_)(make_exchange(
            nlohmann::json({{"recipe_id", recipe_id}, {"count", count}})
                .dump())),
        connection);
  }
  // レシピは定数で渡すので、回数と取り違えにくい
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  http::Response bulk(std::int64_t recipe_id, int count) {
    return bulk(recipe_id, count, *connection_);
  }

  static nlohmann::json body_of(const http::Response& response) {
    EXPECT_EQ(response.status, 200) << response.body;
    return nlohmann::json::parse(response.body);
  }

  const sim::SystemClock system_clock_;
  sim::AdjustableClock clock_{system_clock_};
  sim::Random random_;
  std::unique_ptr<db::Connection> connection_ = connect();
  const master::Items items_ = make_items();
  const master::Recipes recipes_ = make_recipes();

 private:
  master::Items make_items() {
    run("TRUNCATE items", {});
    run("INSERT INTO items "
        "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
        "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
        "(3001, '鉄鉱石', 'material', 1, 999, NULL), "
        "(3002, '宝石', 'material', 2, 999, NULL), "
        "(4001, '水薬', 'consumable', 1, 99, 10)",
        {});
    return master::Items(*connection_);
  }

  master::Recipes make_recipes() {
    run("TRUNCATE recipes, recipe_materials", {});
    run("INSERT INTO recipes (id, output_item_id, coins_cost, success_rate) "
        "VALUES (1, 1001, 100, 10000), (2, 4001, 0, 10000), (3, 4001, 10, 0), "
        "(4, 4001, 1, 5000), (5, 9999, 0, 10000), (6, 3001, 0, 10000)",
        {});
    run("INSERT INTO recipe_materials (recipe_id, item_id, quantity) VALUES "
        "(1, 3002, 2), (1, 3001, 10), (2, 3001, 1), (3, 3001, 1), "
        "(4, 3001, 1), (5, 3001, 1), (6, 3001, 1)",
        {});
    return master::Recipes(*connection_);
  }
};

TEST_F(SynthesizeDatabaseTest, ConsumesAndGrantsOnce) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 15});
  add_slot({.item_uid = 2, .item_id = kGem, .quantity = 2});
  add_slot({.item_uid = 3, .item_id = kStone, .quantity = 50}, kOther);
  const State other = state(kOther);

  EXPECT_EQ(
      body_of(single(kSwordRecipe)),
      nlohmann::json(
          {{"recipe_id", kSwordRecipe},
           {"success", true},
           {"item",
            {{"item_uid", 100},
             {"item_id", kSword},
             {"quantity", 1},
             {"acquired_at", "2026-01-02T00:00:00.000Z"}}},
           {"consumed", nlohmann::json::array(
                            {quantity_of({.item_id = kStone, .quantity = 10}),
                             quantity_of({.item_id = kGem, .quantity = 2})})},
           {"coins", 900}}));
  // 0 個になった枠は消える
  EXPECT_EQ(state(), (State{.slots = {{100, kSword, 1}, {1, kStone, 5}},
                            .coins = 900,
                            .summaries = {"レシピ 1 の合成に成功した"}}));
  EXPECT_EQ(state(kOther), other);

  const auto history = connection_->begin()->execute(
      "SELECT type, created_at FROM histories", {});
  ASSERT_EQ(history.rows.size(), 1U);
  EXPECT_EQ(history.rows[0].at(0).get<std::string>(), "synthesis");
  EXPECT_EQ(history.rows[0].at(1).get<db::Timestamp>(), kNow);
}

TEST_F(SynthesizeDatabaseTest, TakesAllMaterialsBeforeGrantingSameItem) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 3});
  const State before = state();
  // できる石は、同じリクエストの素材に使えない
  expect_error(bulk(kStoneRecipe, 4), 422, "insufficient_materials");
  EXPECT_EQ(state(), before);

  const nlohmann::json body = body_of(bulk(kStoneRecipe, 3));
  EXPECT_EQ(
      body.at("consumed"),
      nlohmann::json::array({quantity_of({.item_id = kStone, .quantity = 3})}));
  // 先に 3 個とも使うので、元の枠は消え、新しい枠に 1 個ずつ増える
  std::vector<std::int32_t> quantities;
  for (const nlohmann::json& item : body.at("items")) {
    quantities.push_back(item.at("quantity").get<std::int32_t>());
  }
  EXPECT_EQ(quantities, (std::vector<std::int32_t>{1, 2, 3}));
  EXPECT_EQ(state().slots, (std::vector<SlotRow>{{100, kStone, 3}}));
}

TEST_F(SynthesizeDatabaseTest, ConsumesEvenWhenFailed) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 5});
  EXPECT_EQ(
      body_of(single(kFailingRecipe)),
      nlohmann::json({{"recipe_id", kFailingRecipe},
                      {"success", false},
                      {"item", nullptr},
                      {"consumed", nlohmann::json::array({quantity_of(
                                       {.item_id = kStone, .quantity = 1})})},
                      {"coins", 990}}));
  EXPECT_EQ(
      body_of(bulk(kFailingRecipe, 2)),
      nlohmann::json({{"recipe_id", kFailingRecipe},
                      {"success_count", 0},
                      {"failure_count", 2},
                      {"items", nlohmann::json::array()},
                      {"consumed", nlohmann::json::array({quantity_of(
                                       {.item_id = kStone, .quantity = 2})})},
                      {"coins", 970}}));
  EXPECT_EQ(state(), (State{.slots = {{1, kStone, 2}},
                            .coins = 970,
                            .summaries = std::vector<std::string>(
                                3, "レシピ 3 の合成に失敗した")}));
}

TEST_F(SynthesizeDatabaseTest, TakesMaterialsFromOldestSlots) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 3});
  add_slot({.item_uid = 2,
            .item_id = kStone,
            .quantity = 3,
            .acquired_at = kNow - 2h});
  add_slot({.item_uid = 3, .item_id = kStone, .quantity = 3});
  // 2 の全部と、同じ時刻なら番号の小さい 1 の一部を減らす
  body_of(bulk(kFailingRecipe, 5));
  EXPECT_EQ(state().slots,
            (std::vector<SlotRow>{{1, kStone, 1}, {3, kStone, 3}}));
  // 残りをちょうど使い切る
  body_of(bulk(kFailingRecipe, 4));
  EXPECT_TRUE(state().slots.empty());
}

TEST_F(SynthesizeDatabaseTest, ReturnsSlotAfterEachSuccess) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 10});
  add_slot({.item_uid = 2, .item_id = kPotion, .quantity = 97});
  const nlohmann::json body = body_of(bulk(kPotionRecipe, 4));
  EXPECT_EQ(body["success_count"], 4);
  EXPECT_EQ(body["failure_count"], 0);
  EXPECT_EQ(body["coins"], 1000);
  std::vector<std::int64_t> quantities;
  for (const auto& item : body["items"]) {
    EXPECT_EQ(item["item_uid"], 2);
    EXPECT_EQ(item["acquired_at"], "2026-01-01T23:00:00.000Z");
    quantities.push_back(item["quantity"].get<std::int64_t>());
  }
  // 上限を超える分は切り捨てる。成功の数には入れる
  EXPECT_EQ(quantities, (std::vector<std::int64_t>{98, 99, 99, 99}));
  EXPECT_EQ(state().slots,
            (std::vector<SlotRow>{{1, kStone, 6}, {2, kPotion, 99}}));
}

TEST_F(SynthesizeDatabaseTest, GrantsSeparateSlotsForUnstackableItem) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 200});
  add_slot({.item_uid = 2, .item_id = kGem, .quantity = 40});
  run("UPDATE wallets SET coins = 2000 WHERE user_id = $1", {kUser});
  const nlohmann::json body = body_of(bulk(kSwordRecipe, 20));
  ASSERT_EQ(body["items"].size(), 20U);
  EXPECT_EQ(
      body["consumed"],
      nlohmann::json::array({quantity_of({.item_id = kStone, .quantity = 200}),
                             quantity_of({.item_id = kGem, .quantity = 40})}));
  EXPECT_EQ(body["coins"], 0);
  const State after = state();
  ASSERT_EQ(after.slots.size(), 20U);
  for (std::size_t i = 0; i < after.slots.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(body["items"][i]["item_uid"], std::get<0>(after.slots[i]));
    EXPECT_EQ(std::get<1>(after.slots[i]), kSword);
  }
  EXPECT_EQ(after.summaries.size(), 20U);
}

TEST_F(SynthesizeDatabaseTest, ChangesNothingWhenShort) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 30});
  add_slot({.item_uid = 2, .item_id = kGem, .quantity = 5});
  // ほかのユーザーの分は数えない
  add_slot({.item_uid = 3, .item_id = kGem, .quantity = 5}, kOther);
  const State before = state();
  // 2 回分はあるが、3 回分の宝石が 1 つ足りない
  expect_error(bulk(kSwordRecipe, 3), 422, "insufficient_materials");
  EXPECT_EQ(state(), before);

  run("UPDATE wallets SET coins = 199 WHERE user_id = $1", {kUser});
  expect_error(bulk(kSwordRecipe, 2), 422, "insufficient_coins");
  expect_error(bulk(kSwordRecipe, 3), 422, "insufficient_materials");
  EXPECT_EQ(state().slots, before.slots);
  EXPECT_EQ(state().coins, 199);
  EXPECT_TRUE(state().summaries.empty());

  // 422 では乱数を引かない
  sim::Random untouched;
  EXPECT_EQ(random_.fraction(sim::kDrawStream),
            untouched.fraction(sim::kDrawStream));
}

TEST_F(SynthesizeDatabaseTest, SameSeedGivesSameResults) {
  std::vector<std::vector<std::string>> summaries;
  for (int i = 0; i < 2; ++i) {
    SetUp();
    random_.reseed(7);
    add_slot({.item_uid = 1, .item_id = kStone, .quantity = 100});
    const nlohmann::json body = body_of(bulk(kHalfRecipe, 20));
    EXPECT_EQ(body["success_count"], body["items"].size());
    EXPECT_EQ(
        body["success_count"].get<int>() + body["failure_count"].get<int>(),
        20);
    // 20 回とも同じ結果になるのは、50 万回に 1 回ほど
    EXPECT_GT(body["success_count"], 0);
    EXPECT_GT(body["failure_count"], 0);
    summaries.push_back(state().summaries);
  }
  EXPECT_EQ(summaries[0], summaries[1]);
}

TEST_F(SynthesizeDatabaseTest, RejectsBeforeWaiting) {
  const auto handler = synthesis_handler(recipes_, items_, clock_, random_);
  const auto respond = [&](const server::ExchangePtr& exchange) {
    server::Step step = handler(exchange);
    step = std::get<server::Offload>(step.action).work(*connection_)();
    // 待つなら、ここで std::bad_variant_access になる
    return std::get<http::Response>(step.action);
  };
  expect_error(respond(make_exchange(R"({"recipe_id":0})")), 400,
               "invalid_parameter");
  expect_error(respond(make_exchange(R"({"recipe_id":99})")), 404,
               "recipe_not_found");
  expect_error(respond(std::make_shared<server::Exchange>()), 401,
               "unauthorized");
}

TEST_F(SynthesizeDatabaseTest, FailureKeepsEverything) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 10});
  const State before = state();
  EXPECT_THROW(single(kBrokenRecipe), std::runtime_error);
  EXPECT_EQ(state(), before);

  // 3 回目の履歴を書く所で失敗する
  run("CREATE FUNCTION fail_third() RETURNS trigger LANGUAGE plpgsql AS "
      "'BEGIN IF (SELECT count(*) FROM histories) >= 2 THEN "
      "RAISE EXCEPTION ''test''; END IF; RETURN NEW; END'",
      {});
  run("CREATE TRIGGER fail_third BEFORE INSERT ON histories "
      "FOR EACH ROW EXECUTE FUNCTION fail_third()",
      {});
  EXPECT_THROW(bulk(kHalfRecipe, 3), std::exception);
  run("DROP TRIGGER fail_third ON histories", {});
  run("DROP FUNCTION fail_third()", {});
  EXPECT_EQ(state(), before);
}

TEST_F(SynthesizeDatabaseTest, ReadsMaterialsAfterWaitingForLock) {
  add_slot({.item_uid = 1, .item_id = kStone, .quantity = 3});
  const auto holder = connect();
  auto locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));
  locked->execute("UPDATE inventories SET quantity = 2 WHERE item_uid = 1", {});
  const auto worker = connect();
  auto response = std::async(std::launch::async,
                             [&] { return bulk(kPotionRecipe, 3, *worker); });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  locked->commit();
  expect_error(response.get(), 422, "insufficient_materials");
  EXPECT_EQ(state().slots, (std::vector<SlotRow>{{1, kStone, 2}}));
}

TEST_F(SynthesizeDatabaseTest, ReturnsUnauthorizedWhenUserDisappears) {
  server::Step step = synthesis_handler(
      recipes_, items_, clock_, random_)(make_exchange(R"({"recipe_id":1})"));
  step = std::get<server::Offload>(step.action).work(*connection_)();
  run("DELETE FROM users WHERE id = $1", {kUser});
  expect_error(finish(std::move(step), *connection_), 401, "unauthorized");
}

}  // namespace
}  // namespace ghost::synthesis
