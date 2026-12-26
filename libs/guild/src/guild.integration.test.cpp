#include "ghost/guild/guild.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <latch>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"

namespace ghost::guild {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

constexpr std::int64_t kUsers = 100;
// 同時に加入するスレッドの数。
// 1 本ずつ接続するので、
// PostgreSQL の既定の max_connections (100) より少なくする
constexpr std::int64_t kJoiners = 50;

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kStart + 1ms; }
};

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

std::string code_of(const std::variant<Membership, http::Error>& result) {
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? "" : error->code;
}

// count 本のスレッドが、それぞれ接続し、開始をそろえて work を動かす。
// 接続か work の例外は、その文章をそのスレッドの結果にする
std::vector<std::string> run_concurrently(
    std::int64_t count,
    const std::function<std::string(db::Connection&, std::int64_t)>& work) {
  std::vector<std::string> results(static_cast<std::size_t>(count));
  std::latch ready(count);
  {
    std::vector<std::jthread> threads;
    threads.reserve(results.size());
    for (std::int64_t i = 0; i < count; ++i) {
      threads.emplace_back([&, i] {
        std::string& result = results.at(static_cast<std::size_t>(i));
        std::unique_ptr<db::Connection> connection;
        try {
          connection = connect();
        } catch (const std::exception& error) {
          result = error.what();
        }
        // 失敗しても数え、ほかのスレッドが待ち続けないようにする。
        // 数えるのはここの 1 回だけにする
        ready.arrive_and_wait();
        if (connection == nullptr) {
          return;
        }
        try {
          result = work(*connection, i);
        } catch (const std::exception& error) {
          result = error.what();
        }
      });
    }
  }
  return results;
}

class GuildDatabaseTest : public ::testing::Test {
 protected:
  // ギルド 1 は定員 30、2 は定員 2。共有のコインの初期値は 500、今の値は 700。
  // ユーザーは 1 から kUsers まで。名前は "user-<番号>"
  void SetUp() override {
    run("TRUNCATE users, guilds, guild_members, wallets", {});
    run("INSERT INTO wallets (user_id, paid_gems, free_gems, coins) "
        "SELECT i, 0, 0, 1000 FROM generate_series(1, $1) AS i",
        {kUsers});
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "SELECT i, 'user-' || i, 1, $1, $2, $2 FROM generate_series(1, $3) "
        "AS i",
        {kStart, kEnd, kUsers});
    run("INSERT INTO guilds (id, name, capacity, member_count, "
        "initial_shared_coins, shared_coins) "
        "VALUES (2, 'second', 2, 0, 500, 700), (1, 'first', 30, 0, 500, 700)",
        {});
  }

  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  std::variant<Membership, http::Error> join_guild(
      db::Connection& connection, std::int64_t id, std::int64_t user_id,
      const std::function<void()>& wait_in_lock = [] {}) {
    const auto transaction = connection.begin();
    auto result = join(*transaction, id, user_id, clock_, wait_in_lock);
    transaction->commit();
    return result;
  }

  std::variant<Membership, http::Error> join_guild(std::int64_t id,
                                                   std::int64_t user_id) {
    return join_guild(*connection_, id, user_id);
  }

  // 1 行目の bigint の列を読む。
  // int の列と sum() の結果は、bigint に変えてから渡す
  std::int64_t integer(const std::string& sql,
                       const std::vector<db::Value>& params) {
    return run(sql, params).rows.at(0).at(0).get<std::int64_t>();
  }

  std::int64_t member_rows(std::int64_t id) {
    return integer("SELECT count(*) FROM guild_members WHERE guild_id = $1",
                   {id});
  }

  std::int64_t member_count(std::int64_t id) {
    return integer("SELECT member_count::bigint FROM guilds WHERE id = $1",
                   {id});
  }

  std::unique_ptr<db::Connection> connection_ = connect();
  FixedClock clock_;
};

TEST_F(GuildDatabaseTest, JoinsAndReadsState) {
  const auto joined = join_guild(1, 7);
  const auto& membership = std::get<Membership>(joined);
  EXPECT_EQ(membership.guild_id, 1);
  EXPECT_EQ(membership.member_count, 1);
  EXPECT_EQ(membership.capacity, 30);
  EXPECT_TRUE(membership.joined_at == kStart + 1ms);
  ASSERT_TRUE(std::holds_alternative<Membership>(join_guild(1, 3)));
  EXPECT_EQ(member_rows(1), 2);
  EXPECT_EQ(member_count(1), 2);

  const auto transaction = connection_->begin();
  const auto state = read_guild(*transaction, 1);
  const auto& guild = std::get<Guild>(state);
  EXPECT_EQ(guild.name, "first");
  EXPECT_EQ(guild.capacity, 30);
  EXPECT_EQ(guild.member_count, 2);
  EXPECT_EQ(guild.shared_coins, 700);
  // 同じ日時なので、user_id の昇順
  ASSERT_EQ(guild.members.size(), 2U);
  EXPECT_EQ(guild.members.at(0).user_id, 3);
  EXPECT_EQ(guild.members.at(0).name, "user-3");
  EXPECT_EQ(guild.members.at(1).user_id, 7);
  EXPECT_TRUE(guild.members.at(1).joined_at == kStart + 1ms);
}

TEST_F(GuildDatabaseTest, ListsFirstHundredMembersInOrder) {
  run("TRUNCATE users", {});
  run("INSERT INTO users (id, name, level, created_at, "
      "access_token_expires_at, refresh_token_expires_at) "
      "SELECT i, 'u', 1, $1, $2, $2 FROM generate_series(1, 150) AS i",
      {kStart, kEnd});
  run("UPDATE guilds SET capacity = 200 WHERE id = 1", {});
  // user_id が大きいほど早く加入したことにして、joined_at で並ぶかを見る
  run("INSERT INTO guild_members (user_id, guild_id, joined_at) "
      "SELECT i, 1, $1::timestamptz + make_interval(secs => 200 - i) "
      "FROM generate_series(1, 150) AS i",
      {kStart});
  const auto transaction = connection_->begin();
  const auto guild = std::get<Guild>(read_guild(*transaction, 1));
  ASSERT_EQ(guild.members.size(), 100U);
  EXPECT_EQ(guild.members.front().user_id, 150);
  EXPECT_EQ(guild.members.back().user_id, 51);
}

TEST_F(GuildDatabaseTest, RejectsWithoutChange) {
  EXPECT_EQ(code_of(join_guild(3, 1)), "guild_not_found");
  ASSERT_EQ(code_of(join_guild(2, 1)), "");
  EXPECT_EQ(code_of(join_guild(2, 1)), "already_in_guild");
  // 別のギルドにも入れない
  EXPECT_EQ(code_of(join_guild(1, 1)), "already_in_guild");
  ASSERT_EQ(code_of(join_guild(2, 2)), "");
  EXPECT_EQ(code_of(join_guild(2, 3)), "guild_full");
  // 加入済みの確認が、定員の確認より先
  EXPECT_EQ(code_of(join_guild(2, 1)), "already_in_guild");
  EXPECT_EQ(member_rows(1), 0);
  EXPECT_EQ(member_rows(2), 2);
  EXPECT_EQ(member_count(2), 2);
}

TEST_F(GuildDatabaseTest, HoldsLockWhileWaitingAndThenReadsClock) {
  const auto other = connect();
  std::string sqlstate;
  const auto result = join_guild(*connection_, 1, 1, [&] {
    const auto transaction = other->begin();
    try {
      transaction->execute(
          "SELECT 1 FROM guilds WHERE id = 1 FOR UPDATE NOWAIT", {});
    } catch (const db::Error& error) {
      sqlstate = error.sqlstate();
    }
  });
  EXPECT_EQ(code_of(result), "");
  // lock_not_available
  EXPECT_EQ(sqlstate, "55P03");
}

// 加入が 1 つの行を取り合っても、人数と行数がずれないか
TEST_F(GuildDatabaseTest, FillsOnlyUpToCapacityWhenJoinedConcurrently) {
  const auto codes = run_concurrently(
      kJoiners, [&](db::Connection& connection, std::int64_t i) {
        return "ok:" + code_of(join_guild(connection, 1, i + 1));
      });
  std::map<std::string, int> counts;
  for (const std::string& code : codes) {
    ++counts[code];
  }
  EXPECT_EQ(counts,
            (std::map<std::string, int>{{"ok:", 30}, {"ok:guild_full", 20}}));
  EXPECT_EQ(member_rows(1), 30);
  EXPECT_EQ(member_count(1), 30);
}

// 加入が確定していく間に詳細を読んでも、人数とメンバーの数がずれないか
TEST_F(GuildDatabaseTest, ReadsConsistentSnapshotWhileJoining) {
  run("UPDATE guilds SET capacity = 100 WHERE id = 1", {});
  std::latch ready(kJoiners + 1);
  std::atomic<std::int64_t> remaining{kJoiners};
  std::atomic<std::int64_t> reads{0};
  std::atomic<std::int64_t> mismatches{0};
  std::atomic<std::int64_t> failures{0};
  {
    std::vector<std::jthread> threads;
    threads.reserve(static_cast<std::size_t>(kJoiners) + 1);
    threads.emplace_back([&] {
      std::unique_ptr<db::Connection> connection;
      try {
        connection = connect();
      } catch (const std::exception&) {
        ++failures;
      }
      // 失敗しても数え、ほかのスレッドが待ち続けないようにする
      ready.arrive_and_wait();
      if (connection == nullptr) {
        return;
      }
      try {
        while (remaining.load() > 0) {
          const auto transaction = connection->begin();
          const auto state = read_guild(*transaction, 1);
          transaction->commit();
          const auto& guild = std::get<Guild>(state);
          ++reads;
          if (static_cast<std::size_t>(guild.member_count) !=
              guild.members.size()) {
            ++mismatches;
          }
        }
      } catch (const std::exception&) {
        ++failures;
      }
    });
    for (std::int64_t i = 0; i < kJoiners; ++i) {
      threads.emplace_back([&, i] {
        std::unique_ptr<db::Connection> connection;
        try {
          connection = connect();
        } catch (const std::exception&) {
          ++failures;
        }
        ready.arrive_and_wait();
        try {
          if (connection != nullptr &&
              code_of(join_guild(*connection, 1, i + 1)) != "") {
            ++failures;
          }
        } catch (const std::exception&) {
          ++failures;
        }
        --remaining;
      });
    }
  }
  EXPECT_EQ(failures.load(), 0);
  EXPECT_GT(reads.load(), 0);
  EXPECT_EQ(mismatches.load(), 0);
  EXPECT_EQ(member_rows(1), kJoiners);
  EXPECT_EQ(member_count(1), kJoiners);
}

// 1 人が 2 つのギルドに同時に加入しても、成功は 1 つだけか
TEST_F(GuildDatabaseTest, JoinsOnlyOneGuildWhenJoinedConcurrently) {
  // 定員に達すると guild_full になり、確かめたいことと分けられない。
  // ギルド 2 にも全員が入れるようにする
  run("UPDATE guilds SET capacity = 30 WHERE id = 2", {});
  for (std::int64_t user_id = 1; user_id <= 20; ++user_id) {
    SCOPED_TRACE(user_id);
    const auto codes =
        run_concurrently(2, [&](db::Connection& connection, std::int64_t i) {
          return "ok:" + code_of(join_guild(connection, i + 1, user_id));
        });
    EXPECT_EQ(std::multiset<std::string>(codes.begin(), codes.end()),
              (std::multiset<std::string>{"ok:", "ok:already_in_guild"}));
  }
  EXPECT_EQ(member_rows(1) + member_rows(2), 20);
  EXPECT_EQ(member_count(1), member_rows(1));
  EXPECT_EQ(member_count(2), member_rows(2));
}

std::string donate_code(const std::variant<Donation, http::Error>& result) {
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? "" : error->code;
}

TEST_F(GuildDatabaseTest, DonatesAndRejectsWithoutChange) {
  ASSERT_EQ(code_of(join_guild(1, 1)), "");
  const auto donate_as = [this](std::int64_t id, std::int64_t user_id,
                                std::int64_t coins) {
    const auto transaction = connection_->begin();
    auto result = donate(*transaction, id, user_id, coins, [] {});
    transaction->commit();
    return result;
  };
  const auto donated = donate_as(1, 1, 300);
  const auto& donation = std::get<Donation>(donated);
  EXPECT_EQ(donation.shared_coins, 1000);
  EXPECT_EQ(donation.coins, 700);

  EXPECT_EQ(donate_code(donate_as(3, 1, 1)), "guild_not_found");
  EXPECT_EQ(donate_code(donate_as(1, 2, 1)), "not_a_member");
  EXPECT_EQ(donate_code(donate_as(2, 1, 1)), "not_a_member");
  EXPECT_EQ(donate_code(donate_as(1, 1, 701)), "insufficient_coins");
  EXPECT_EQ(integer("SELECT shared_coins FROM guilds WHERE id = 1", {}), 1000);
  EXPECT_EQ(integer("SELECT coins FROM wallets WHERE user_id = 1", {}), 700);
  EXPECT_EQ(integer("SELECT coins FROM wallets WHERE user_id = 2", {}), 1000);
}

// 同時の寄付が 1 つの行を取り合っても、増えた分と減った分が合うか
TEST_F(GuildDatabaseTest, KeepsTotalsEqualWhenDonatedConcurrently) {
  run("UPDATE guilds SET capacity = 100 WHERE id = 1", {});
  for (std::int64_t user_id = 1; user_id <= kJoiners; ++user_id) {
    ASSERT_EQ(code_of(join_guild(1, user_id)), "");
  }
  // 1 人 1000 コインのうち、600 ずつを 2 回寄付するので、2 回目は足りない
  std::vector<std::string> codes(static_cast<std::size_t>(kJoiners) * 2);
  std::latch ready(kJoiners);
  {
    std::vector<std::jthread> threads;
    threads.reserve(static_cast<std::size_t>(kJoiners));
    for (std::int64_t i = 0; i < kJoiners; ++i) {
      threads.emplace_back([&, i] {
        const auto first = static_cast<std::size_t>(i) * 2;
        std::unique_ptr<db::Connection> connection;
        try {
          connection = connect();
        } catch (const std::exception& error) {
          codes.at(first) = error.what();
          codes.at(first + 1) = error.what();
        }
        // 失敗しても数え、ほかのスレッドが待ち続けないようにする
        ready.arrive_and_wait();
        if (connection == nullptr) {
          return;
        }
        try {
          for (std::size_t round = 0; round < 2; ++round) {
            const auto transaction = connection->begin();
            const auto result = donate(*transaction, 1, i + 1, 600, [] {});
            transaction->commit();
            codes.at(first + round) = donate_code(result);
          }
        } catch (const std::exception& error) {
          codes.at(first) = error.what();
          codes.at(first + 1) = error.what();
        }
      });
    }
  }
  std::map<std::string, int> counts;
  for (const std::string& code : codes) {
    ++counts[code];
  }
  EXPECT_EQ(counts, (std::map<std::string, int>{
                        {"", static_cast<int>(kJoiners)},
                        {"insufficient_coins", static_cast<int>(kJoiners)}}));
  EXPECT_EQ(integer("SELECT shared_coins FROM guilds WHERE id = 1", {}),
            700 + kJoiners * 600);
  EXPECT_EQ(integer("SELECT sum(coins)::bigint FROM wallets", {}),
            kUsers * 1000 - kJoiners * 600);
}

TEST_F(GuildDatabaseTest, RestoresGuilds) {
  ASSERT_EQ(code_of(join_guild(1, 1)), "");
  ASSERT_EQ(code_of(join_guild(2, 2)), "");
  run("UPDATE guilds SET shared_coins = 1", {});
  {
    const auto transaction = connection_->begin();
    restore_guilds(*transaction);
    transaction->commit();
  }
  EXPECT_EQ(member_rows(1) + member_rows(2), 0);
  EXPECT_EQ(member_count(1) + member_count(2), 0);
  EXPECT_EQ(integer("SELECT sum(shared_coins)::bigint FROM guilds", {}), 1000);
  EXPECT_EQ(integer("SELECT initial_shared_coins FROM guilds WHERE id = 1", {}),
            500);
  EXPECT_EQ(code_of(join_guild(1, 1)), "");
}

TEST_F(GuildDatabaseTest, HandlesRequest) {
  const auto post = [this](const std::string& id) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {{"Authorization", "Bearer user-1"}};
    exchange->parameters = {{"guild_id", id}};
    const server::Step first = join_handler(clock_)(exchange);
    const server::Step last =
        std::get<server::Offload>(first.action).work(*connection_)();
    return std::get<http::Response>(last.action);
  };
  const auto get = [this] {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {{"Authorization", "Bearer user-1"}};
    exchange->parameters = {{"guild_id", "1"}};
    const server::Step first = guild_handler(clock_)(exchange);
    const server::Step after_work =
        std::get<server::Offload>(first.action).work(*connection_)();
    // 確定したあとに遅延を待ってから応答する
    const server::Step last = std::get<server::Wait>(after_work.action).next();
    return std::get<http::Response>(last.action);
  };
  const auto joined = post("1");
  EXPECT_EQ(joined.status, 200);
  EXPECT_EQ(nlohmann::json::parse(joined.body)["joined_at"],
            "2026-01-01T00:00:00.001Z");
  EXPECT_EQ(post("2").status, 409);
  EXPECT_EQ(nlohmann::json::parse(get().body),
            nlohmann::json({{"id", 1},
                            {"name", "first"},
                            {"capacity", 30},
                            {"member_count", 1},
                            {"members",
                             {{{"user_id", 1},
                               {"name", "user-1"},
                               {"joined_at", "2026-01-01T00:00:00.001Z"}}}},
                            {"shared_coins", 700}}));
}

}  // namespace
}  // namespace ghost::guild
