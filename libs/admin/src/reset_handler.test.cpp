#include "ghost/admin/reset_handler.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/error.hpp"
#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kReal = std::chrono::sys_days{2026y / 12 / 24};
constexpr sim::Clock::TimePoint kFixed = std::chrono::sys_days{2030y / 1 / 1};

class RealClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kReal; }
};

class ResetHandler : public ::testing::Test {
 protected:
  // どの設定も、既定と違う値にする
  void SetUp() override {
    clock_.set_fixed(kFixed);
    random_.reseed(7);
    EXPECT_EQ(injection_.change_endpoint("GET /a",
                                         {.max_delay = 9ms, .reset_rate = 1.0}),
              sim::ChangeResult::kChanged);
    EXPECT_EQ(injection_.change_target(
                  "b", {.max_delay = 9ms, .error_rate = 1.0, .fail_next = 2}),
              sim::ChangeResult::kChanged);
  }

  server::Step first_step(const std::string& body) const {
    return handler_(make_exchange(body));
  }

  // イベント 1 の結果をキャッシュに入れる。
  void fill_ranking_cache() {
    const auto found = ranking_cache_.find(1, kFixed);
    ASSERT_NE(found.aggregation, nullptr);
    found.aggregation->complete(std::make_shared<const ranking::Top>(
        ranking::Top{.event_id = 1, .aggregated_at = kFixed, .entries = {}}));
  }

  bool has_ranking_cache() {
    return ranking_cache_.find(1, kFixed).top != nullptr;
  }

  // 戻っている設定の名前を、空白でつないで返す。乱数の列は 1 つ進む。
  std::string restored() {
    std::string names;
    if (clock_.now() == kReal) {
      names += "clock ";
    }
    sim::Random expected;
    constexpr std::int64_t kMax = 1'000'000'000'000;
    if (random_.uniform("a", 0, kMax) == expected.uniform("a", 0, kMax)) {
      names += "random ";
    }
    const auto settings = injection_.settings();
    const auto& endpoint = settings->endpoints.at("GET /a");
    if (endpoint.min_delay == 2ms && endpoint.max_delay == 3ms &&
        endpoint.reset_rate == 0.0) {
      names += "latency ";
    }
    const auto& target = settings->targets.at("b");
    if (target.min_delay == 4ms && target.max_delay == 5ms &&
        target.error_rate == 0.5 && injection_.fail_next("b") == 0) {
      names += "faults ";
    }
    return names;
  }

  // 流れた SQL を、1 行に 1 つずつつないで返す。
  [[nodiscard]] std::string executed_sql() const {
    std::string sql;
    for (const std::string& statement : connection_.statements) {
      sql += statement;
      sql += '\n';
    }
    return sql;
  }

  // 限定アイテムが 1 つもない DB
  FakeConnection connection_{
      [](const std::string& /*sql*/) { return db::Result{}; }};
  const RealClock real_;
  sim::AdjustableClock clock_{real_};
  sim::Random random_;
  sim::Injection injection_{
      random_,
      {{"GET /a", {.defaults = {.min_delay = 2ms, .max_delay = 3ms}}}},
      {{"b",
        {.defaults = {
             .min_delay = 4ms, .max_delay = 5ms, .error_rate = 0.5}}}}};
  ranking::TopCache ranking_cache_;
  const server::Handler handler_ =
      reset_handler(clock_, random_, injection_, ranking_cache_);
};

TEST_F(ResetHandler, RestoresOnlyGivenSettingsWithoutDatabase) {
  struct Case {
    std::string targets;
    std::string restored;
  };
  for (const auto& [targets, expected] :
       {Case{"[]", ""}, Case{R"(["clock"])", "clock "},
        Case{R"(["random"])", "random "}, Case{R"(["latency"])", "latency "},
        Case{R"(["faults"])", "faults "},
        Case{R"(["latency","clock","latency"])", "clock latency "}}) {
    SCOPED_TRACE(targets);
    SetUp();
    // send_body は、ワーカーを使うと失敗にする
    const http::Response response =
        send_body(handler_, R"({"targets":)" + targets + "}");
    EXPECT_EQ(response.status, 204);
    EXPECT_EQ(response.body, "");
    EXPECT_EQ(restored(), expected);
  }
}

TEST_F(ResetHandler, RestoresEverythingByDefault) {
  for (const std::string body : {"", "{}"}) {
    SCOPED_TRACE(body);
    SetUp();
    connection_.statements.clear();
    const http::Response response = run_to_end(first_step(body), connection_);
    EXPECT_EQ(response.status, 204);
    EXPECT_EQ(restored(), "clock random latency faults ");
    const std::string sql = executed_sql();
    for (const std::string change :
         {"UPDATE limited_item_stocks", "UPDATE raids", "UPDATE guilds",
          "DELETE FROM rooms", "DELETE FROM ranking_scores",
          "DELETE FROM friend_requests", "DELETE FROM receipts",
          "DELETE FROM idempotency_keys"}) {
      EXPECT_NE(sql.find(change), std::string::npos) << change;
    }
    EXPECT_TRUE(sql.ends_with("COMMIT\n")) << sql;
  }
}

// 選んだものの表だけを変え、設定は変えないか
TEST_F(ResetHandler, RestoresOnlyGivenRecords) {
  struct Case {
    std::string target;
    std::string table;
    std::string other_table;
  };
  for (const auto& [target, table, other_table] :
       {Case{"limited_items", "limited_item_stocks", "friend_requests"},
        Case{"friend_requests", "friend_requests", "limited_item"},
        Case{"receipts", "DELETE FROM receipts", "friend_requests"},
        Case{"raids", "UPDATE raids", "limited_item"},
        Case{"rankings", "DELETE FROM ranking_scores", "limited_item"}}) {
    SCOPED_TRACE(target);
    connection_.statements.clear();
    std::string body = R"({"targets":[")";
    body += target;
    body += R"(",")";
    body += target;
    body += R"("]})";
    const http::Response response = run_to_end(first_step(body), connection_);
    EXPECT_EQ(response.status, 204);
    EXPECT_EQ(restored(), "");
    const std::string sql = executed_sql();
    EXPECT_NE(sql.find(table), std::string::npos) << sql;
    EXPECT_EQ(sql.find(other_table), std::string::npos) << sql;
    EXPECT_EQ(sql.find("guild"), std::string::npos) << sql;
    EXPECT_TRUE(sql.ends_with("COMMIT\n")) << sql;
  }
}

TEST_F(ResetHandler, RestoresRaidsOnly) {
  const http::Response response =
      run_to_end(first_step(R"({"targets":["raids"]})"), connection_);
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(restored(), "");
  bool touched_raids = false;
  for (const std::string& sql : connection_.statements) {
    touched_raids = touched_raids || sql.find("raids") != std::string::npos;
    EXPECT_EQ(sql.find("limited_item"), std::string::npos) << sql;
  }
  EXPECT_TRUE(touched_raids);
  EXPECT_EQ(connection_.statements.back(), "COMMIT");
}

TEST_F(ResetHandler, RestoresOnlyGuildsInLockOrder) {
  const http::Response response =
      run_to_end(first_step(R"({"targets":["guilds","guilds"]})"), connection_);
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(restored(), "");
  ASSERT_EQ(connection_.statements.size(), 4U);
  EXPECT_NE(connection_.statements.at(0).find("FROM guilds ORDER BY id"),
            std::string::npos);
  EXPECT_NE(connection_.statements.at(1).find("DELETE FROM guild_members"),
            std::string::npos);
  EXPECT_EQ(connection_.statements.back(), "COMMIT");
}

TEST_F(ResetHandler, LocksSharedTablesInOrder) {
  const auto locking_index = [this](const std::string& table) {
    for (std::size_t i = 0; i < connection_.statements.size(); ++i) {
      const std::string& sql = connection_.statements.at(i);
      if (sql.find("FOR UPDATE") != std::string::npos &&
          sql.find(table) != std::string::npos) {
        return static_cast<int>(i);
      }
    }
    return -1;
  };
  const std::string body =
      R"({"targets":["rankings","rooms","guilds","raids","limited_items"]})";
  const http::Response response = run_to_end(first_step(body), connection_);
  EXPECT_EQ(response.status, 204);
  const int stocks = locking_index("limited_item_stocks");
  const int raids = locking_index("FROM raids");
  const int guilds = locking_index("FROM guilds");
  const int rooms = locking_index("FROM rooms");
  const int events = locking_index("ranking_events");
  EXPECT_GE(stocks, 0);
  EXPECT_GT(raids, stocks);
  EXPECT_GT(guilds, raids);
  EXPECT_GT(rooms, guilds);
  EXPECT_GT(events, rooms);
  EXPECT_EQ(connection_.statements.back(), "COMMIT");
}

TEST_F(ResetHandler, RestoresRankingsWithoutOtherSettings) {
  const http::Response response =
      run_to_end(first_step(R"({"targets":["rankings"]})"), connection_);
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(restored(), "");
  ASSERT_GE(connection_.statements.size(), 4U);
  EXPECT_NE(connection_.statements.front().find("ranking_events"),
            std::string::npos);
  EXPECT_EQ(connection_.statements.back(), "COMMIT");
}

TEST_F(ResetHandler, ClearsRankingCacheAfterCommit) {
  for (const std::string body : {R"({"targets":["rankings"]})", ""}) {
    SCOPED_TRACE(body);
    ASSERT_NO_FATAL_FAILURE(fill_ranking_cache());
    const server::Next next = run_work(first_step(body), connection_);
    EXPECT_EQ(connection_.statements.back(), "COMMIT");
    EXPECT_TRUE(has_ranking_cache());
    static_cast<void>(next());
    EXPECT_FALSE(has_ranking_cache());
  }
}

TEST_F(ResetHandler, KeepsRankingCacheForOtherTargets) {
  ASSERT_NO_FATAL_FAILURE(fill_ranking_cache());
  static_cast<void>(
      run_to_end(first_step(R"({"targets":["rooms","clock"]})"), connection_));
  EXPECT_TRUE(has_ranking_cache());
}

TEST_F(ResetHandler, RestoresOnlyRoomsInLockOrder) {
  const http::Response response =
      run_to_end(first_step(R"({"targets":["rooms"]})"), connection_);
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(restored(), "");
  ASSERT_EQ(connection_.statements.size(), 4U);
  EXPECT_NE(connection_.statements.at(0).find("FROM rooms ORDER BY id"),
            std::string::npos);
  EXPECT_NE(connection_.statements.at(1).find("DELETE FROM room_members"),
            std::string::npos);
  EXPECT_NE(connection_.statements.at(2).find("DELETE FROM rooms"),
            std::string::npos);
  EXPECT_EQ(connection_.statements.back(), "COMMIT");
}

TEST_F(ResetHandler, RestoresRoomsByDefault) {
  static_cast<void>(run_to_end(first_step(""), connection_));
  EXPECT_TRUE(std::ranges::any_of(
      connection_.statements, [](const std::string& statement) {
        return statement.find("DELETE FROM rooms") != std::string::npos;
      }));
}

// 在庫の行を先にロックする処理とデッドロックにならないように、記録は最後に消す
TEST_F(ResetHandler, ClearsIdempotencyKeysLastInSameTransaction) {
  const std::string clear = "DELETE FROM idempotency_keys";
  static_cast<void>(run_work(first_step(""), connection_));
  ASSERT_GE(connection_.statements.size(), 3U);
  EXPECT_EQ(*(connection_.statements.end() - 2), clear);
  EXPECT_EQ(std::ranges::count(connection_.statements, "COMMIT"), 1);

  connection_.statements.clear();
  const http::Response response =
      run_to_end(first_step(R"({"targets":["idempotency"]})"), connection_);
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(connection_.statements,
            std::vector<std::string>({clear, "COMMIT"}));
  EXPECT_EQ(restored(), "");

  connection_.statements.clear();
  static_cast<void>(
      run_work(first_step(R"({"targets":["limited_items"]})"), connection_));
  EXPECT_EQ(std::ranges::count(connection_.statements, clear), 0);
}

TEST_F(ResetHandler, RestoresSettingsAfterCommit) {
  const server::Next next = run_work(first_step(""), connection_);
  ASSERT_FALSE(connection_.statements.empty());
  EXPECT_EQ(connection_.statements.back(), "COMMIT");
  EXPECT_EQ(restored(), "");
  static_cast<void>(next());
  EXPECT_EQ(restored(), "clock random latency faults ");
}

TEST_F(ResetHandler, RestoresNothingWhenDatabaseFails) {
  FakeConnection failing([](const std::string& /*sql*/) -> db::Result {
    throw db::Error("failed", "55P03", false);
  });
  EXPECT_THROW(static_cast<void>(run_work(first_step(""), failing)), db::Error);
  EXPECT_EQ(restored(), "");
}

TEST_F(ResetHandler, RejectsInvalidBodyWithoutChange) {
  for (const std::string body :
       {" ", R"({"target":["clock"]})",
        R"({"targets":["clock","random","latency","faults","none"]})",
        R"({"targets":["limited_items","none"]})", R"({"targets":["Clock"]})",
        R"({"targets":["rooms","room"]})", R"({"targets":[""]})",
        // 対象にない名前
        R"({"targets":["clock","fault"]})", R"({"targets":["Raids"]})"}) {
    SCOPED_TRACE(body);
    const http::Response response = send_body(handler_, body);
    EXPECT_EQ(response.status, 400);
    EXPECT_EQ(error_code(response), "invalid_parameter");
    EXPECT_EQ(restored(), "");
  }
}

}  // namespace
}  // namespace ghost::admin
