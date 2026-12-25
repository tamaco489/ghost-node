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
#include "ghost/quest/finish.hpp"
#include "ghost/quest/progress.hpp"
#include "ghost/quest/progress_list.hpp"
#include "ghost/quest/start.hpp"
#include "ghost/sim/adjustable_clock.hpp"

namespace ghost::quest {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2};
constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

constexpr std::int64_t kSword = 1001;
constexpr std::int64_t kStone = 3001;
constexpr std::int64_t kWood = 3002;

// 石を 5 個と剣を 2 本、必ず落とす。木は落とさない
constexpr std::int64_t kCertain = 10;
// 石と木を 1〜500 個、半分の割合で落とす
constexpr std::int64_t kRandom = 11;
// マスターにないアイテムを、石のあとに落とす
constexpr std::int64_t kBroken = 12;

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

// 応答と、注入した遅延を待ってから返したか。
struct Reply {
  http::Response response;
  bool waited;
};

nlohmann::json json_of(const Reply& reply) {
  EXPECT_EQ(reply.response.status, 200) << reply.response.body;
  EXPECT_TRUE(reply.waited);
  return nlohmann::json::parse(reply.response.body);
}

struct ExpectedError {
  int status;
  std::string code;
  bool waited;
};

void expect_error(const Reply& reply, const ExpectedError& expected) {
  EXPECT_EQ(reply.response.status, expected.status) << reply.response.body;
  EXPECT_EQ(nlohmann::json::parse(reply.response.body)["error"]["code"],
            expected.code);
  EXPECT_EQ(reply.waited, expected.waited);
}

class QuestsDatabaseTest : public ::testing::Test {
 protected:
  // 2 人のスタミナを、100 秒前に 50 にする
  void SetUp() override {
    run("TRUNCATE users, staminas, inventories, quest_progress, histories", {});
    for (const std::int64_t id : {kUser, kOther}) {
      run("INSERT INTO users (id, name, level, created_at, "
          "access_token_expires_at, refresh_token_expires_at) "
          "VALUES ($1, 'test', 1, $2, $3, $3)",
          {id, kNow, kNow + 24h});
      run("INSERT INTO staminas (user_id, current, updated_at) "
          "VALUES ($1, 50, $2)",
          {id, kNow - 100s});
    }
    clock_.set_fixed(kNow);
  }

  void run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    transaction->execute(sql, params);
    transaction->commit();
  }

  std::int64_t integer(const std::string& sql,
                       const std::vector<db::Value>& params) {
    return connection_->begin()
        ->execute(sql, params)
        .rows.at(0)
        .at(0)
        .get<std::int64_t>();
  }

  void set_stamina(std::int32_t current) {
    run("UPDATE staminas SET current = $2 WHERE user_id = $1",
        {kUser, current});
  }

  // DB に書いたスタミナ
  std::int64_t stamina(std::int64_t user_id = kUser) {
    return integer("SELECT current::bigint FROM staminas WHERE user_id = $1",
                   {user_id});
  }

  // アイテムの、すべての枠の合計
  std::int64_t owned(std::int64_t item_id, std::int64_t user_id = kUser) {
    return integer(
        "SELECT COALESCE(sum(quantity), 0)::bigint FROM inventories "
        "WHERE item_id = $1 AND user_id = $2",
        {item_id, user_id});
  }

  void set_progress(const std::optional<Progress>& progress,
                    std::int64_t user_id = kUser) {
    const auto transaction = connection_->begin();
    replace_progress(*transaction, user_id, progress);
    transaction->commit();
  }

  // 進行中のクエスト。なければ 0
  std::int64_t in_progress(std::int64_t user_id = kUser) {
    const auto transaction = connection_->begin();
    const auto progress = read_progress(*transaction, user_id);
    return progress ? progress->quest_id : 0;
  }

  // 処理を最後まで進める。
  static Reply send(const server::Handler& handler, const std::string& quest_id,
                    db::Connection& connection) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->parameters = {{"quest_id", quest_id}};
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(kUser)}};
    server::Step step = handler(exchange);
    step = std::get<server::Offload>(step.action).work(connection)();
    if (auto* wait = std::get_if<server::Wait>(&step.action)) {
      return {.response = std::get<http::Response>(wait->next().action),
              .waited = true};
    }
    return {.response = std::get<http::Response>(step.action), .waited = false};
  }

  Reply list() { return send(progress_list_handler(clock_), "", *connection_); }
  Reply start(const std::string& quest_id, db::Connection& connection) {
    return send(start_handler(quests_, clock_), quest_id, connection);
  }
  Reply start(const std::string& quest_id) {
    return start(quest_id, *connection_);
  }
  Reply finish(const std::string& quest_id, db::Connection& connection) {
    return send(finish_handler(quests_, items_, clock_, random_), quest_id,
                connection);
  }
  Reply finish(const std::string& quest_id) {
    return finish(quest_id, *connection_);
  }

  // 所持品を空にし、進行中にした kRandom を終えたときの drops。
  nlohmann::json draw_once() {
    run("TRUNCATE inventories", {});
    set_progress(Progress{.quest_id = kRandom, .started_at = kNow});
    return json_of(finish(std::to_string(kRandom)))["drops"];
  }

  const sim::SystemClock system_clock_;
  sim::AdjustableClock clock_{system_clock_};
  sim::Random random_{1};
  std::unique_ptr<db::Connection> connection_ = connect();
  const master::Items items_ = make_items();
  const master::Quests quests_ = make_quests();

 private:
  master::Items make_items() {
    run("TRUNCATE items", {});
    run("INSERT INTO items "
        "(id, name, category, rarity, max_stack, stamina_recovery) VALUES "
        "(1001, '鉄の剣', 'weapon', 3, 1, NULL), "
        "(3001, '石', 'material', 1, 999, NULL), "
        "(3002, '木', 'material', 1, 999, NULL)",
        {});
    return master::Items(*connection_);
  }

  master::Quests make_quests() {
    run("TRUNCATE quests, quest_drops", {});
    run("INSERT INTO quests (id, name, stamina_cost) VALUES "
        "(10, '草原', 10), (11, '洞窟', 20), (12, '沼', 1)",
        {});
    run("INSERT INTO quest_drops "
        "(quest_id, item_id, probability, min_quantity, max_quantity) VALUES "
        "(10, 1001, 10000, 2, 2), (10, 3001, 10000, 5, 5), "
        "(10, 3002, 0, 1, 1), (11, 3001, 5000, 1, 500), "
        "(11, 3002, 5000, 1, 500), (12, 3001, 10000, 1, 1), "
        "(12, 9999, 10000, 1, 1)",
        {});
    return master::Quests(*connection_);
  }
};

TEST_F(QuestsDatabaseTest, StartsAndFinishesQuest) {
  EXPECT_EQ(json_of(list()),
            nlohmann::json({{"data", nlohmann::json::array()}}));
  // 200 秒後に、1 回復する
  EXPECT_EQ(
      json_of(start("10")),
      nlohmann::json({{"quest_id", 10},
                      {"started_at", "2026-01-02T00:00:00.000Z"},
                      {"stamina",
                       {{"current", 40},
                        {"max", 100},
                        {"recover_interval_seconds", 300},
                        {"next_recover_at", "2026-01-02T00:03:20.000Z"}}}}));
  EXPECT_EQ(stamina(), 40);
  const nlohmann::json progress = {{"quest_id", 10},
                                   {"started_at", "2026-01-02T00:00:00.000Z"}};
  EXPECT_EQ(json_of(list()),
            nlohmann::json({{"data", nlohmann::json::array({progress})}}));

  // 剣は 1 本ずつ別の枠になる。落ちなかった木は入れない
  const nlohmann::json sword = {{"item_id", kSword}, {"quantity", 2}};
  const nlohmann::json stone = {{"item_id", kStone}, {"quantity", 5}};
  EXPECT_EQ(json_of(finish("10")),
            nlohmann::json({{"quest_id", 10},
                            {"drops", nlohmann::json::array({sword, stone})}}));
  EXPECT_EQ(integer("SELECT count(*) FROM inventories WHERE user_id = $1 "
                    "AND acquired_at = $2",
                    {kUser, kNow}),
            3);
  EXPECT_EQ(owned(kSword), 2);
  EXPECT_EQ(owned(kStone), 5);
  EXPECT_EQ(owned(kWood), 0);
  EXPECT_EQ(in_progress(), 0);
  EXPECT_EQ(integer("SELECT count(*) FROM histories", {}), 0);
  // ほかのユーザーは変わらない
  EXPECT_EQ(stamina(kOther), 50);
  EXPECT_EQ(owned(kStone, kOther), 0);

  // 終えたら、また始められる
  EXPECT_EQ(json_of(start("10"))["stamina"]["current"], 30);
}

TEST_F(QuestsDatabaseTest, ChecksStartInOrderWithoutChange) {
  for (const std::string id : {"0", "-1", "01", "a", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    expect_error(start(id), {400, "invalid_parameter", false});
    expect_error(finish(id), {400, "invalid_parameter", false});
  }
  expect_error(start("13"), {404, "quest_not_found", false});
  expect_error(finish("13"), {404, "quest_not_found", false});

  set_stamina(19);
  expect_error(start("11"), {422, "insufficient_stamina", true});
  EXPECT_EQ(stamina(), 19);
  EXPECT_EQ(in_progress(), 0);

  // スタミナも足りないが、進行中のものがあることを先に返す
  set_progress(Progress{.quest_id = kCertain, .started_at = kNow});
  expect_error(start("11"), {409, "quest_in_progress", true});
  // 同じクエストでも始められない
  set_stamina(50);
  expect_error(start("10"), {409, "quest_in_progress", true});
  EXPECT_EQ(stamina(), 50);
  EXPECT_EQ(in_progress(), kCertain);
}

TEST_F(QuestsDatabaseTest, CountsRecoveredStamina) {
  // 300 秒で 1 回復し、ちょうど足りる
  set_stamina(9);
  clock_.set_fixed(kNow + 199s);
  expect_error(start("10"), {422, "insufficient_stamina", true});
  clock_.set_fixed(kNow + 200s);
  const auto started = json_of(start("10"));
  EXPECT_EQ(started["stamina"]["current"], 0);
  EXPECT_EQ(started["stamina"]["next_recover_at"], "2026-01-02T00:08:20.000Z");
}

TEST_F(QuestsDatabaseTest, RejectsFinishOfQuestNotStarted) {
  set_progress(Progress{.quest_id = kCertain, .started_at = kNow}, kOther);
  expect_error(finish("10"), {409, "quest_not_started", true});
  EXPECT_EQ(in_progress(kOther), kCertain);

  set_progress(Progress{.quest_id = kRandom, .started_at = kNow});
  expect_error(finish("10"), {409, "quest_not_started", true});
  EXPECT_EQ(in_progress(), kRandom);
  EXPECT_EQ(owned(kStone), 0);
}

TEST_F(QuestsDatabaseTest, DiscardsPartAboveMaxStack) {
  run("INSERT INTO inventories (user_id, item_id, quantity, acquired_at) "
      "VALUES ($1, 3001, 996, $2)",
      {kUser, kNow});
  const nlohmann::json sword = {{"item_id", kSword}, {"quantity", 2}};
  const nlohmann::json stone = {{"item_id", kStone}, {"quantity", 3}};
  set_progress(Progress{.quest_id = kCertain, .started_at = kNow});
  EXPECT_EQ(json_of(finish("10"))["drops"],
            nlohmann::json::array({sword, stone}));
  // 1 つも加えられなければ、含めない
  set_progress(Progress{.quest_id = kCertain, .started_at = kNow});
  EXPECT_EQ(json_of(finish("10"))["drops"], nlohmann::json::array({sword}));
  EXPECT_EQ(owned(kStone), 999);
  EXPECT_EQ(owned(kSword), 4);
}

TEST_F(QuestsDatabaseTest, RejectedFinishDoesNotShiftDraws) {
  std::vector<nlohmann::json> expected;
  expected.reserve(10);
  for (int i = 0; i < 10; ++i) {
    expected.push_back(draw_once());
  }
  random_.reseed(1);
  for (const nlohmann::json& drops : expected) {
    set_progress(std::nullopt);
    expect_error(finish("11"), {409, "quest_not_started", true});
    EXPECT_EQ(draw_once(), drops);
  }
}

TEST_F(QuestsDatabaseTest, FailureKeepsProgressAndInventory) {
  // 石を加えたあとで失敗する
  set_progress(Progress{.quest_id = kBroken, .started_at = kNow});
  EXPECT_THROW(finish("12"), std::runtime_error);
  EXPECT_EQ(in_progress(), kBroken);
  EXPECT_EQ(owned(kStone), 0);

  // 始めるときは、スタミナを減らしたあとで失敗する
  set_progress(std::nullopt);
  run("CREATE FUNCTION fail_change() RETURNS trigger LANGUAGE plpgsql AS "
      "'BEGIN RAISE EXCEPTION ''test''; END'",
      {});
  run("CREATE TRIGGER fail_change BEFORE INSERT ON quest_progress "
      "FOR EACH ROW EXECUTE FUNCTION fail_change()",
      {});
  EXPECT_THROW(start("10"), std::exception);
  run("DROP TRIGGER fail_change ON quest_progress", {});
  run("DROP FUNCTION fail_change()", {});
  EXPECT_EQ(stamina(), 50);
  EXPECT_EQ(in_progress(), 0);
}

TEST_F(QuestsDatabaseTest, WaitsForOtherStartOfSameUser) {
  const auto holder = connect();
  auto first = holder->begin();
  ASSERT_TRUE(std::holds_alternative<Started>(
      start_quest(*first, kUser, *quests_.find(kCertain), clock_)));
  const auto worker = connect();
  auto second =
      std::async(std::launch::async, [&] { return start("11", *worker); });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  first->commit();
  expect_error(second.get(), {409, "quest_in_progress", true});
  EXPECT_EQ(stamina(), 40);
  EXPECT_EQ(in_progress(), kCertain);
}

TEST_F(QuestsDatabaseTest, ReadsClockAfterWaitingForLock) {
  const auto holder = connect();
  auto locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));
  const auto worker = connect();
  auto started =
      std::async(std::launch::async, [&] { return start("10", *worker); });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  clock_.set_fixed(kNow + 200s);
  locked->commit();
  const auto body = json_of(started.get());
  EXPECT_EQ(body["stamina"]["current"], 41);
  EXPECT_EQ(body["started_at"], "2026-01-02T00:03:20.000Z");
}

TEST_F(QuestsDatabaseTest, FinishReadsClockAfterWaitingForLock) {
  set_progress(Progress{.quest_id = kCertain, .started_at = kNow});
  const auto holder = connect();
  auto locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));
  const auto worker = connect();
  auto finished =
      std::async(std::launch::async, [&] { return finish("10", *worker); });
  EXPECT_TRUE(wait_for_blocked(*connection_));
  clock_.set_fixed(kNow + 200s);
  locked->commit();
  EXPECT_EQ(finished.get().response.status, 200);
  EXPECT_EQ(integer("SELECT count(*) FROM inventories "
                    "WHERE item_id = $1 AND acquired_at = $2",
                    {kStone, kNow + 200s}),
            1);
}

}  // namespace
}  // namespace ghost::quest
