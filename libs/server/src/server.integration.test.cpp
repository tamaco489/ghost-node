#include "ghost/server/server.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ghost/db/connection.hpp"
#include "test_server.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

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
                      .database = environment("GHOST_TEST_DB_NAME")});
}

// 1 つの SQL だけのトランザクションを確定し、結果を返す。
db::Result run(db::Connection& connection, const std::string& sql,
               const std::vector<db::Value>& params = {}) {
  const auto transaction = connection.begin();
  db::Result result = transaction->execute(sql, params);
  transaction->commit();
  return result;
}

std::int64_t read_number(const db::Result& result) {
  return result.rows.at(0).at(0).get<std::int64_t>();
}

http::Response number(std::int64_t value) {
  return text(std::to_string(value));
}

// SQL を 1 つ流し、結果の数を返す処理。
Handler query(WorkerGroup group, std::string sql) {
  return [group, sql = std::move(sql)](const ExchangePtr&) {
    return on_worker(
        group,
        [sql](db::Connection& connection) {
          return read_number(run(connection, sql));
        },
        number);
  };
}

// id の行をロックしてから、数を 1 増やす処理。
Handler increment(WorkerGroup group) {
  return [group](const ExchangePtr& exchange) {
    return on_worker(
        group,
        [exchange](db::Connection& connection) {
          const std::int64_t id = std::stoll(exchange->parameters.at("id"));
          const auto transaction = connection.begin();
          transaction->execute(
              "SELECT id FROM counters WHERE id = $1 FOR UPDATE", {id});
          const std::int64_t value = read_number(transaction->execute(
              "UPDATE counters SET value = value + 1 WHERE id = $1 "
              "RETURNING value",
              {id}));
          transaction->commit();
          return value;
        },
        number);
  };
}

class ServerDatabase : public ::testing::Test {
 protected:
  void SetUp() override {
    run(*connection_, "DROP TABLE IF EXISTS counters");
    run(*connection_,
        "CREATE TABLE counters (id bigint PRIMARY KEY, value bigint NOT NULL)");
    run(*connection_, "INSERT INTO counters VALUES (1, 0)");
  }

  std::int64_t value() {
    return read_number(
        run(*connection_, "SELECT value FROM counters WHERE id = 1"));
  }

  // id が 1 の行をロックする。壊すと外れる。
  std::unique_ptr<db::Transaction> lock_row() {
    auto transaction = locker_->begin();
    transaction->execute("SELECT id FROM counters WHERE id = 1 FOR UPDATE", {});
    return transaction;
  }

  // sql の結果が expected になるまで待つ。ならなければ false を返す。
  [[nodiscard]] bool wait_for(const std::string& sql, std::int64_t expected) {
    const auto limit = Clock::now() + kGuard;
    while (Clock::now() < limit) {
      if (read_number(run(*connection_, sql)) == expected) {
        return true;
      }
      std::this_thread::sleep_for(milliseconds{10});
    }
    return false;
  }

  [[nodiscard]] bool wait_blocked(std::int64_t count) {
    return wait_for(
        "SELECT count(*) FROM pg_stat_activity "
        "WHERE cardinality(pg_blocking_pids(pid)) > 0",
        count);
  }

  std::unique_ptr<db::Connection> connection_ = connect();
  std::unique_ptr<db::Connection> locker_ = connect();
};

TEST_F(ServerDatabase, RunsSqlWithParameters) {
  Server::Router load;
  load.add("POST", "/counters/{id}", increment(WorkerGroup::kGeneral));
  RunningServer server(std::move(load), {}, make_options(), connect);
  Client client(server->load_port());
  for (const auto* expected : {"1", "2"}) {
    client.send(request("POST", "/counters/1"));
    const auto response = client.receive();
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(response.body, expected);
  }
  EXPECT_EQ(value(), 2);
}

TEST_F(ServerDatabase, OpensAllConnectionsAtStartAndClosesThem) {
  // connection_ を開いたあとに始まった、ほかの接続の数。locker_ の 1 本を含む
  const std::string count =
      "SELECT count(*) FROM pg_stat_activity "
      "WHERE backend_type = 'client backend' AND backend_start > ("
      "SELECT backend_start FROM pg_stat_activity "
      "WHERE pid = pg_backend_pid())";
  const ServerOptions defaults;
  auto options = make_options();
  options.general_workers = defaults.general_workers;
  options.contention_workers = defaults.contention_workers;
  // 一般と競合のワーカーが 16 本ずつと、管理用のワーカーが 1 本
  constexpr std::int64_t kServerConnections = 33;
  constexpr std::int64_t kLockerConnections = 1;
  {
    const RunningServer server({}, {}, options, connect);
    EXPECT_EQ(read_number(run(*connection_, count)),
              kServerConnections + kLockerConnections);
  }
  EXPECT_TRUE(wait_for(count, 1));
}

TEST_F(ServerDatabase, FailsOnceAndReconnectsAfterConnectionIsLost) {
  Server::Router load;
  load.add("GET", "/pid",
           query(WorkerGroup::kGeneral, "SELECT pg_backend_pid()::bigint"));
  load.add("GET", "/ok", [](const ExchangePtr&) { return text("ok"); });
  RunningServer server(std::move(load), {}, make_options(), connect);
  Client client(server->load_port());
  client.send(request("GET", "/pid"));
  const std::string first = client.receive().body;
  // サーバーの側で終わるまで待つ
  run(*connection_, "SELECT pg_terminate_backend($1::bigint::int, 10000)::int",
      {std::int64_t{std::stoll(first)}});

  client.send(request("GET", "/ok"));
  EXPECT_EQ(client.receive().status, 200);
  // 隠れて再試行しないので、切れた接続を使った 1 件は失敗する
  client.send(request("GET", "/pid"));
  EXPECT_EQ(client.receive().status, 500);
  client.send(request("GET", "/pid"));
  const auto response = client.receive();
  EXPECT_EQ(response.status, 200);
  EXPECT_NE(response.body, first);
}

TEST_F(ServerDatabase, RollsBackAndKeepsNoStateWhenWorkThrows) {
  Server::Router load;
  const auto fail_after = [&load](const char* path, const std::string& last) {
    load.add("POST", path, [last](const ExchangePtr&) {
      return on_worker(
          WorkerGroup::kGeneral,
          [last](db::Connection& connection) -> std::int64_t {
            const auto transaction = connection.begin();
            transaction->execute("SET LOCAL lock_timeout = '1ms'", {});
            transaction->execute("UPDATE counters SET value = 100", {});
            if (!last.empty()) {
              transaction->execute(last, {});
            }
            throw std::runtime_error("途中で抜ける");
          },
          number);
    });
  };
  fail_after("/throws", "");
  fail_after("/bad-sql", "SELECT 1 / 0");
  load.add("GET", "/timeout",
           query(WorkerGroup::kGeneral,
                 "SELECT setting::bigint FROM pg_settings "
                 "WHERE name = 'lock_timeout'"));
  load.add("POST", "/counters/{id}", increment(WorkerGroup::kGeneral));
  // 一般の組は 1 本なので、どの処理も同じ接続を使う
  RunningServer server(std::move(load), {}, make_options(), connect);
  Client client(server->load_port());
  int expected = 0;
  for (const auto* path : {"/throws", "/bad-sql"}) {
    SCOPED_TRACE(path);
    client.send(request("POST", path));
    EXPECT_EQ(client.receive().status, 500);
    EXPECT_EQ(value(), expected);
    client.send(request("GET", "/timeout"));
    EXPECT_EQ(client.receive().body, "5000");
    client.send(request("POST", "/counters/1"));
    EXPECT_EQ(client.receive().body, std::to_string(++expected));
  }
}

TEST_F(ServerDatabase, KeepsOtherGroupsRunningWhileContentionWaitsForLock) {
  Server::Router load;
  load.add("POST", "/counters/{id}", increment(WorkerGroup::kContention));
  load.add("GET", "/general", query(WorkerGroup::kGeneral, "SELECT 2::bigint"));
  Server::Router admin;
  admin.add("GET", "/admin", query(WorkerGroup::kAdmin, "SELECT 3::bigint"));
  auto options = make_options();
  options.contention_workers.threads = kContentionWorkers;
  RunningServer server(std::move(load), std::move(admin), options, connect);

  auto lock = lock_row();
  // 1 件はキューで待つ
  constexpr std::size_t kRequests = kContentionWorkers + 1;
  std::deque<Client> waiting;
  while (waiting.size() < kRequests) {
    waiting.emplace_back(server->load_port())
        .send(request("POST", "/counters/1"));
  }
  ASSERT_TRUE(wait_blocked(kContentionWorkers));

  Client general(server->load_port());
  general.send(request("GET", "/general"));
  EXPECT_EQ(general.receive().body, "2");
  Client admin_client(server->admin_port());
  admin_client.send(request("GET", "/admin"));
  EXPECT_EQ(admin_client.receive().body, "3");
  EXPECT_TRUE(wait_blocked(kContentionWorkers)) << "先にロックが外れた";

  lock.reset();
  for (Client& client : waiting) {
    EXPECT_EQ(client.receive().status, 200);
  }
  EXPECT_EQ(value(), kRequests);
}

TEST_F(ServerDatabase, CommitsAfterClientDisconnects) {
  Server::Router load;
  load.add("POST", "/counters/{id}", increment(WorkerGroup::kGeneral));
  RunningServer server(std::move(load), {}, make_options(), connect);
  auto lock = lock_row();
  {
    Client client(server->load_port());
    client.send(request("POST", "/counters/1"));
    ASSERT_TRUE(wait_blocked(1));
  }
  // 切断に気づいてから、続きを進める
  ASSERT_TRUE(server.wait_no_connections());
  EXPECT_EQ(value(), 0);
  lock.reset();
  EXPECT_TRUE(wait_for("SELECT value FROM counters WHERE id = 1", 1));

  Client client(server->load_port());
  client.send(request("POST", "/counters/1"));
  EXPECT_EQ(client.receive().body, "2");
}

TEST_F(ServerDatabase, StopGivesUpWhileSqlIsRunning) {
  Server::Router load;
  load.add("POST", "/counters/{id}", increment(WorkerGroup::kGeneral));
  auto options = make_options();
  options.stop_timeout = milliseconds{100};
  RunningServer server(std::move(load), {}, options, connect);
  auto lock = lock_row();
  Client client(server->load_port());
  client.send(request("POST", "/counters/1"));
  ASSERT_TRUE(wait_blocked(1));

  server.stop();
  EXPECT_TRUE(server->has_running_work());
  lock.reset();
  const auto limit = Clock::now() + kGuard;
  while (server->has_running_work() && Clock::now() < limit) {
    std::this_thread::yield();
  }
  EXPECT_FALSE(server->has_running_work());
}

}  // namespace
}  // namespace ghost::server
