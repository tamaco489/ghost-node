#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/error.hpp"
#include "ghost/master/events.hpp"
#include "ghost/master/gachas.hpp"
#include "ghost/master/items.hpp"
#include "ghost/master/login_bonus_rewards.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/master/recipes.hpp"
#include "ghost/master/version.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::master {
namespace {

using std::chrono::milliseconds;

// 呼んだ順に、決めた行を返すか、決めた例外を投げる接続。
class FakeConnection final : public db::Connection {
 public:
  explicit FakeConnection(std::vector<std::vector<db::Row>> results)
      : results_(std::move(results)) {}
  explicit FakeConnection(db::Error error) : error_(std::move(error)) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      if (connection_.error_) {
        throw db::Error(*connection_.error_);
      }
      return {.rows = connection_.results_.at(connection_.next_++)};
    }
    void commit() override {}

   private:
    FakeConnection& connection_;
  };

  std::vector<std::vector<db::Row>> results_;
  std::size_t next_ = 0;
  std::optional<db::Error> error_;
};

// 決めた時刻を返す時計。
class FakeClock final : public sim::Clock {
 public:
  explicit FakeClock(TimePoint now) : now_(now) {}

  [[nodiscard]] TimePoint now() const override { return now_; }
  void set(TimePoint now) { now_ = now; }

 private:
  TimePoint now_;
};

sim::Clock::TimePoint at(const std::string& text) {
  const auto time = sim::parse_rfc3339(text);
  if (!time) {
    throw std::invalid_argument(text);
  }
  return *time;
}

template <typename Loaded>
std::string load_failure(FakeConnection connection) {
  try {
    const Loaded loaded(connection);
  } catch (const std::exception& error) {
    return error.what();
  }
  return "";
}

Version make_version() {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::string("0123456789ab"),
        db::Timestamp(std::chrono::sys_days(std::chrono::year{2026} /
                                            std::chrono::December / 24) +
                      std::chrono::hours{4} +
                      std::chrono::microseconds{1500})}}});
  return Version(connection);
}

Items make_items() {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{1001}, "鉄の剣", "weapon", 3, 1,
        std::optional<std::int32_t>()},
       {std::int64_t{4001}, "水薬", "consumable", 1, 99, 10}}});
  return Items(connection);
}

Quests make_quests() {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{1}, "草原", 5}, {std::int64_t{2}, "洞窟", 10}},
      {{std::int64_t{1}, std::int64_t{1001}, 2500, 1, 3},
       {std::int64_t{1}, std::int64_t{4001}, 10000, 1, 1}}});
  return Quests(connection);
}

db::Row event_row(std::int64_t id, const std::string& starts_at,
                  const std::string& ends_at) {
  return {id, "イベント", "ranking", at(starts_at), at(ends_at)};
}

Events make_events(std::vector<db::Row> rows) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{std::move(rows)});
  return Events(connection);
}

http::Response run(const server::Handler& handler,
                   const std::vector<http::Header>& headers = {}) {
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = headers;
  const server::Step step = handler(exchange);
  const auto* wait = std::get_if<server::Wait>(&step.action);
  EXPECT_NE(wait, nullptr);
  if (wait == nullptr) {
    return {};
  }
  EXPECT_EQ(wait->delay, milliseconds{0});
  const server::Step last = wait->next();
  const auto* response = std::get_if<http::Response>(&last.action);
  EXPECT_NE(response, nullptr);
  return response == nullptr ? http::Response{} : *response;
}

std::optional<std::string> header_of(const http::Response& response,
                                     const std::string& name) {
  for (const http::Header& header : response.headers) {
    if (header.name == name) {
      return header.value;
    }
  }
  return std::nullopt;
}

TEST(MasterVersion, ReturnsVersionAndUpdatedAt) {
  const Version version = make_version();
  EXPECT_EQ(version.version(), "0123456789ab");
  const http::Response response = run(version_handler(version));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"version", "0123456789ab"},
                            {"updated_at", "2026-12-24T04:00:00.001Z"}}));
}

TEST(MasterVersion, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Version>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}})),
            "マスターの情報 (master_meta) が 1 行もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure<Version>(
                FakeConnection(db::Error("failed", "42P01", false))),
            "マスターの情報の表 (master_meta) がない。"
            "just db-load all でデータを入れてから、もう一度起動する");
}

TEST(MasterItemList, ReturnsAllItemsWithEtag) {
  const Items items = make_items();
  const Version version = make_version();
  const http::Response response = run(item_list_handler(items, version));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(header_of(response, "ETag"), "\"0123456789ab\"");
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"data",
                             {{{"id", 1001},
                               {"name", "鉄の剣"},
                               {"category", "weapon"},
                               {"rarity", 3},
                               {"max_stack", 1},
                               {"stamina_recovery", nullptr}},
                              {{"id", 4001},
                               {"name", "水薬"},
                               {"category", "consumable"},
                               {"rarity", 1},
                               {"max_stack", 99},
                               {"stamina_recovery", 10}}}}}));
}

TEST(MasterItemList, ReturnsNotModifiedWhenEtagMatches) {
  const Items items = make_items();
  const Version version = make_version();
  const server::Handler handler = item_list_handler(items, version);
  for (const std::string condition : {"\"0123456789ab\"", "W/\"0123456789ab\"",
                                      "\"zzzzzzzzzzzz\", "
                                      "\"0123456789ab\"",
                                      "*"}) {
    SCOPED_TRACE(condition);
    const http::Response response =
        run(handler, {{.name = "if-none-match", .value = condition}});
    EXPECT_EQ(response.status, 304);
    EXPECT_TRUE(response.body.empty());
    EXPECT_EQ(header_of(response, "ETag"), "\"0123456789ab\"");
  }
}

TEST(MasterItemList, ReturnsBodyWhenEtagDiffers) {
  const Items items = make_items();
  const Version version = make_version();
  const server::Handler handler = item_list_handler(items, version);
  for (const std::string condition : {"\"zzzzzzzzzzzz\"", "", "0123456789ab"}) {
    SCOPED_TRACE(condition);
    const http::Response response =
        run(handler, {{.name = "If-None-Match", .value = condition}});
    EXPECT_EQ(response.status, 200);
    EXPECT_FALSE(response.body.empty());
  }
}

TEST(MasterQuests, ReturnsQuestsWithDrops) {
  const Quests quests = make_quests();
  const http::Response response = run(quest_list_handler(quests));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_FALSE(header_of(response, "ETag").has_value());
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"data",
                             {{{"id", 1},
                               {"name", "草原"},
                               {"stamina_cost", 5},
                               {"drops",
                                {{{"item_id", 1001},
                                  {"probability", 0.25},
                                  {"min_quantity", 1},
                                  {"max_quantity", 3}},
                                 {{"item_id", 4001},
                                  {"probability", 1.0},
                                  {"min_quantity", 1},
                                  {"max_quantity", 1}}}}},
                              {{"id", 2},
                               {"name", "洞窟"},
                               {"stamina_cost", 10},
                               {"drops", nlohmann::json::array()}}}}}));
}

TEST(MasterQuests, FindsQuestById) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{10}, "草原", 5}, {std::int64_t{12}, "洞窟", 10}}, {}});
  const Quests quests(connection);
  for (const std::int64_t id : {10, 12}) {
    SCOPED_TRACE(id);
    const Quest* quest = quests.find(id);
    ASSERT_NE(quest, nullptr);
    EXPECT_EQ(quest->id, id);
  }
  for (const std::int64_t id : {1, 11, 13}) {
    SCOPED_TRACE(id);
    EXPECT_EQ(quests.find(id), nullptr);
  }
}

TEST(MasterQuests, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Quests>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}, {}})),
            "クエストのマスター (quests) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(
      load_failure<Quests>(FakeConnection(db::Error("failed", "42P01", false))),
      "クエストのマスターの表 (quests、quest_drops) がない。"
      "just db-load all でデータを入れてから、もう一度起動する");
}

TEST(MasterRecipes, FindsRecipeWithMaterials) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{1}, std::int64_t{1002}, std::int64_t{5'000'000'000}, 7000},
       {std::int64_t{2}, std::int64_t{1004}, std::int64_t{0}, 10000}},
      {{std::int64_t{1}, std::int64_t{3001}, 10},
       {std::int64_t{1}, std::int64_t{3031}, 2},
       // 親のない素材は読み飛ばす
       {std::int64_t{3}, std::int64_t{3001}, 1}}});
  const Recipes recipes(connection);
  const Recipe* recipe = recipes.find(1);
  ASSERT_NE(recipe, nullptr);
  EXPECT_EQ(recipe->id, 1);
  EXPECT_EQ(recipe->output_item_id, 1002);
  EXPECT_EQ(recipe->coins_cost, 5'000'000'000);
  EXPECT_EQ(recipe->success_rate_basis_points, 7000);
  ASSERT_EQ(recipe->materials.size(), 2U);
  EXPECT_EQ(recipe->materials[0].item_id, 3001);
  EXPECT_EQ(recipe->materials[0].quantity, 10);
  EXPECT_EQ(recipe->materials[1].item_id, 3031);
  EXPECT_EQ(recipe->materials[1].quantity, 2);
  ASSERT_NE(recipes.find(2), nullptr);
  EXPECT_TRUE(recipes.find(2)->materials.empty());
  EXPECT_EQ(recipes.find(3), nullptr);
}

TEST(MasterRecipes, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Recipes>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}, {}})),
            "レシピのマスター (recipes) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure<Recipes>(
                FakeConnection(db::Error("failed", "42P01", false))),
            "レシピのマスターの表 (recipes、recipe_materials) がない。"
            "just db-load all でデータを入れてから、もう一度起動する");
}

// 応答の `data` の ID を、並んだ順に返す。
std::vector<std::int64_t> ids_of(const http::Response& response) {
  std::vector<std::int64_t> ids;
  const nlohmann::json body = nlohmann::json::parse(response.body);
  for (const nlohmann::json& element : body.at("data")) {
    ids.push_back(element.at("id").get<std::int64_t>());
  }
  return ids;
}

TEST(MasterEvents, ReturnsEventsFromStartUntilJustBeforeEnd) {
  const Events events = make_events(
      {event_row(1, "2026-01-01T00:00:00Z", "2026-02-01T00:00:00Z")});
  FakeClock clock(at("2025-12-31T23:59:59.999Z"));
  const server::Handler handler = event_list_handler(events, clock);
  // 1 件もなくても、null ではなく空の配列にする
  EXPECT_EQ(run(handler).body, R"({"data":[]})");

  using Ids = std::vector<std::int64_t>;
  for (const std::string now :
       {"2026-01-01T00:00:00Z", "2026-01-01T00:00:00.001Z",
        "2026-01-31T23:59:59.999Z"}) {
    SCOPED_TRACE(now);
    clock.set(at(now));
    EXPECT_EQ(ids_of(run(handler)), Ids{1});
  }
  for (const std::string now :
       {"2026-02-01T00:00:00Z", "2026-02-01T00:00:00.001Z"}) {
    SCOPED_TRACE(now);
    clock.set(at(now));
    EXPECT_EQ(ids_of(run(handler)), Ids{});
  }
}

TEST(MasterEvents, ReturnsAllFieldsWithoutEtag) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{5}, "販売会", "limited_sale",
        at("2026-01-01T09:00:00+09:00"),
        db::Timestamp(at("2026-02-01T00:00:00.001Z")) +
            std::chrono::microseconds{999}}}});
  const Events events(connection);
  const FakeClock clock(at("2026-01-15T00:00:00Z"));
  const http::Response response = run(event_list_handler(events, clock));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_FALSE(header_of(response, "ETag").has_value());
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"data",
                             {{{"id", 5},
                               {"name", "販売会"},
                               {"type", "limited_sale"},
                               {"starts_at", "2026-01-01T00:00:00.000Z"},
                               {"ends_at", "2026-02-01T00:00:00.001Z"}}}}}));
}

TEST(MasterEvents, SortsByStartThenId) {
  const std::string end = "2026-12-31T00:00:00Z";
  const Events events =
      make_events({event_row(3, "2026-01-02T00:00:00Z", end),
                   event_row(1, "2026-01-03T00:00:00Z", end),
                   event_row(4, "2026-01-01T00:00:00Z", end),
                   event_row(2, "2026-01-02T00:00:00Z", end)});
  const FakeClock clock(at("2026-06-01T00:00:00Z"));
  EXPECT_EQ(ids_of(run(event_list_handler(events, clock))),
            (std::vector<std::int64_t>{4, 2, 3, 1}));
}

TEST(MasterEvents, UsesTimeBeforeDelay) {
  const Events events = make_events(
      {event_row(1, "2026-01-01T00:00:00Z", "2026-02-01T00:00:00Z")});
  FakeClock clock(at("2026-01-15T00:00:00Z"));
  const server::Step step = event_list_handler(
      events, clock)(std::make_shared<const server::Exchange>());
  const auto* wait = std::get_if<server::Wait>(&step.action);
  ASSERT_NE(wait, nullptr);
  clock.set(at("2026-03-01T00:00:00Z"));
  const server::Step last = wait->next();
  const auto* response = std::get_if<http::Response>(&last.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(ids_of(*response), std::vector<std::int64_t>{1});
}

TEST(MasterEvents, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Events>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}})),
            "イベントのマスター (events) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(
      load_failure<Events>(FakeConnection(db::Error("failed", "42P01", false))),
      "イベントのマスターの表 (events) がない。"
      "just db-load all でデータを入れてから、もう一度起動する");
}

TEST(MasterGachas, ReadsGachasWithItems) {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::int64_t{1}, at("2026-01-01T00:00:00Z"),
        db::Timestamp(at("2026-02-01T00:00:00.001Z")) +
            std::chrono::microseconds{999},
        std::int64_t{300}, std::int64_t{3000}}},
      {{std::int64_t{1}, std::int64_t{1001}, 9999},
       {std::int64_t{1}, std::int64_t{1002}, 1},
       // 親のない中身は、読み飛ばす
       {std::int64_t{9}, std::int64_t{1003}, 1}}});
  const Gachas gachas(connection);
  const Gacha* gacha = gachas.find(1);
  ASSERT_NE(gacha, nullptr);
  EXPECT_EQ(gacha->id, 1);
  EXPECT_EQ(gacha->starts_at, at("2026-01-01T00:00:00Z"));
  EXPECT_EQ(gacha->ends_at, at("2026-02-01T00:00:00.001Z"));
  EXPECT_EQ(gacha->price_single, 300);
  EXPECT_EQ(gacha->price_ten, 3000);
  ASSERT_EQ(gacha->items.size(), 2U);
  EXPECT_EQ(gacha->items.at(0).item_id, 1001);
  EXPECT_EQ(gacha->items.at(0).probability_basis_points, 9999);
  EXPECT_EQ(gacha->items.at(1).item_id, 1002);
  EXPECT_EQ(gachas.find(9), nullptr);
}

TEST(MasterGachas, GuidesToLoadDataWhenDataIsMissing) {
  EXPECT_EQ(load_failure<Gachas>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}, {}})),
            "ガチャのマスター (gachas) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(
      load_failure<Gachas>(FakeConnection(db::Error("failed", "42P01", false))),
      "ガチャのマスターの表 (gachas、gacha_items) がない。"
      "just db-load all でデータを入れてから、もう一度起動する");
  const auto time = at("2026-01-01T00:00:00Z");
  for (const int probability : {9999, 10001}) {
    SCOPED_TRACE(probability);
    EXPECT_EQ(
        load_failure<Gachas>(FakeConnection(std::vector<std::vector<db::Row>>{
            {{std::int64_t{1}, time, time, std::int64_t{300},
              std::int64_t{3000}}},
            {{std::int64_t{1}, std::int64_t{1001}, probability}}})),
        "ガチャの中身 (gacha_items) の確率の合計が 10000 にならない。"
        "just db-load all でデータを入れてから、もう一度起動する");
  }
}

TEST(MasterEvents, PassesOtherDatabaseErrorThrough) {
  FakeConnection connection(db::Error("failed", "57014", false));
  EXPECT_THROW(Events{connection}, db::Error);
}

TEST(MasterLoginBonusRewards, RequiresEveryDay) {
  EXPECT_EQ(load_failure<LoginBonusRewards>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}})),
            "ログインボーナスの報酬のマスター (login_bonus_rewards) が "
            "1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure<LoginBonusRewards>(
                FakeConnection(db::Error("failed", "42P01", false))),
            "ログインボーナスの報酬のマスターの表 (login_bonus_rewards) が"
            "ない。just db-load all でデータを入れてから、もう一度起動する");
  const db::Row row{"coins", std::optional<std::int64_t>(), 1};
  EXPECT_EQ(load_failure<LoginBonusRewards>(FakeConnection(
                std::vector<std::vector<db::Row>>{std::vector(6, row)})),
            "ログインボーナスの報酬のマスター (login_bonus_rewards) に、"
            "1 日目から 7 日目までがそろっていない");
}

TEST(MasterLoginBonusRewards, PassesOtherDatabaseErrorThrough) {
  FakeConnection connection(db::Error("failed", "57014", false));
  EXPECT_THROW(LoginBonusRewards{connection}, db::Error);
}

TEST(MasterQuests, PassesOtherDatabaseErrorThrough) {
  FakeConnection connection(db::Error("failed", "57014", false));
  EXPECT_THROW(Quests{connection}, db::Error);
  EXPECT_THROW(Version{connection}, db::Error);
  EXPECT_THROW(Gachas{connection}, db::Error);
}

}  // namespace
}  // namespace ghost::master
