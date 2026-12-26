#include "ghost/db/connection.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr std::chrono::seconds kGuard = 20s;

std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(
      std::string(name) + " がない。just test-db で動かす"
    );
  }
  return value;
}

ConnectionOptions make_options() {
  return {
    .host = environment("GHOST_TEST_DB_HOST"),
    .user = environment("GHOST_TEST_DB_USER"),
    .password = environment("GHOST_TEST_DB_PASSWORD"),
    .database = environment("GHOST_TEST_DB_NAME")
  };
}

// 1 つの SQL だけのトランザクションを確定し、結果を返す。
Result run(
  Connection& connection,
  const std::string& sql,
  const std::vector<Value>& params
) {
  const std::unique_ptr<Transaction> transaction = connection.begin();
  Result result = transaction->execute(sql, params);
  transaction->commit();
  return result;
}

// action が投げた Error を返す。投げなければ、テストを失敗にする。
Error catch_error(const std::function<void()>& action) {
  try {
    action();
  } catch (const Error& error) {
    return error;
  }
  ADD_FAILURE() << "Error が投げられない";
  return {"", "", false};
}

class DatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    run(*connection_, "DROP TABLE IF EXISTS items", {});
    run(
      *connection_,
      "CREATE TABLE items (id bigint PRIMARY KEY, quantity int, name text, "
      "created_at timestamptz)",
      {}
    );
  }

  void insert_item(std::int64_t id) {
    run(*connection_, "INSERT INTO items (id, quantity) VALUES ($1, 0)", {id});
  }

  std::int64_t count_items() {
    return run(*connection_, "SELECT count(*) FROM items", {})
      .rows.at(0)
      .at(0)
      .get<std::int64_t>();
  }

  static std::int32_t backend_pid(Transaction& transaction) {
    return transaction.execute("SELECT pg_backend_pid()", {})
      .rows.at(0)
      .at(0)
      .get<std::int32_t>();
  }

  // 別の接続から切り、サーバーの側で終わるまで待つ。
  void terminate(std::int32_t pid) {
    const Result result =
      run(*other_, "SELECT pg_terminate_backend($1, 10000)::int", {pid});
    ASSERT_EQ(result.rows.at(0).at(0).get<std::int32_t>(), 1);
  }

  // pid の接続が、ロックを待ち始めるまで待つ。
  [[nodiscard]] bool wait_until_blocked(std::int32_t pid) {
    const SteadyClock::time_point deadline = SteadyClock::now() + kGuard;
    while (SteadyClock::now() < deadline) {
      const Result result =
        run(*other_, "SELECT cardinality(pg_blocking_pids($1))", {pid});
      if (result.rows.at(0).at(0).get<std::int32_t>() > 0) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }

  std::unique_ptr<Connection> connection_ = connect(make_options());
  std::unique_ptr<Connection> other_ = connect(make_options());
};

TEST_F(DatabaseTest, ReadsWrittenValues) {
  const Timestamp time = std::chrono::sys_days{2026y / 1 / 2} + 3h + 4us;
  const std::unique_ptr<Transaction> transaction = connection_->begin();
  const Result inserted = transaction->execute(
    "INSERT INTO items VALUES ($1, $2, $3, $4), ($5, $6, $7, $8)",
    {std::int64_t{9'000'000'000}, -7, "apple", time, std::int64_t{2},
     std::optional<std::int32_t>(), std::optional<std::string>(),
     std::optional<Timestamp>()}
  );
  EXPECT_EQ(inserted.affected_rows, 2);
  EXPECT_TRUE(inserted.rows.empty());

  const Result read = transaction->execute(
    "SELECT id, quantity, name, created_at FROM items ORDER BY id DESC", {}
  );
  transaction->commit();

  ASSERT_EQ(read.rows.size(), 2);
  const Row& row = read.rows.at(0);
  EXPECT_EQ(row.at(0).get<std::int64_t>(), 9'000'000'000);
  EXPECT_EQ(row.at(1).get<std::int32_t>(), -7);
  EXPECT_EQ(row.at(2).get<std::string>(), "apple");
  EXPECT_TRUE(row.at(3).get<Timestamp>() == time);

  const Row& nulls = read.rows.at(1);
  EXPECT_EQ(nulls.at(1).get_optional<std::int32_t>(), std::nullopt);
  EXPECT_EQ(nulls.at(2).get_optional<std::string>(), std::nullopt);
  EXPECT_FALSE(nulls.at(3).get_optional<Timestamp>().has_value());
  EXPECT_THROW((void)nulls.at(1).get<std::int32_t>(), ValueError);
}

TEST_F(DatabaseTest, CountsAffectedRows) {
  insert_item(1);
  insert_item(2);
  const std::string update = "UPDATE items SET quantity = 5 WHERE id >= $1";
  EXPECT_EQ(run(*connection_, update, {std::int64_t{1}}).affected_rows, 2);
  EXPECT_EQ(run(*connection_, update, {std::int64_t{3}}).affected_rows, 0);
}

TEST_F(DatabaseTest, TreatsSpecialCharactersAsValue) {
  for (const std::string value :
       {"'); DROP TABLE items; --", "a'b\"c;d\\e$1", "日本語\n", ""}) {
    SCOPED_TRACE(value);
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    transaction->execute(
      "INSERT INTO items (id, name) VALUES (1, $1)", {value}
    );
    const Result result =
      transaction->execute("SELECT name FROM items WHERE name = $1", {value});
    ASSERT_EQ(result.rows.size(), 1);
    EXPECT_EQ(result.rows.at(0).at(0).get<std::string>(), value);
  }
}

TEST_F(DatabaseTest, RejectsNulCharacterInsteadOfTruncating) {
  const std::unique_ptr<Transaction> transaction = connection_->begin();
  const Error error = catch_error([&] {
    transaction->execute("SELECT $1", {std::string("a\0b", 3)});
  });
  EXPECT_EQ(error.sqlstate(), "22021");
}

TEST_F(DatabaseTest, KeepsTimestampToMicrosecond) {
  // 書いた値と読んだ値を同じだけ間違えても分かるように、
  // サーバーが読んだ値を文字列でも確かめる
  struct Case {
    Timestamp time;
    std::string text;
  };
  const std::vector<Case> cases{
    {std::chrono::sys_days{2026y / 12 / 31} + 23h + 59min + 59s + 999999us,
     "2026-12-31 23:59:59.999999"},
    {std::chrono::sys_days{1999y / 12 / 31} + 1us,
     "1999-12-31 00:00:00.000001"},
    {std::chrono::sys_days{1969y / 7 / 20} + 123456us,
     "1969-07-20 00:00:00.123456"}
  };
  for (const Case& expected : cases) {
    SCOPED_TRACE(expected.text);
    const Result result = run(
      *connection_,
      "SELECT $1, to_char($1 AT TIME ZONE 'UTC', "
      "'YYYY-MM-DD HH24:MI:SS.US')",
      {expected.time}
    );
    EXPECT_TRUE(result.rows.at(0).at(0).get<Timestamp>() == expected.time);
    EXPECT_EQ(result.rows.at(0).at(1).get<std::string>(), expected.text);
  }
}

TEST_F(DatabaseTest, RollsBackAfterFailure) {
  {
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    transaction->execute("INSERT INTO items (id) VALUES (1)", {});
    const Error error = catch_error([&] {
      transaction->execute("INSERT INTO items (id) VALUES (1)", {});
    });
    EXPECT_EQ(error.sqlstate(), "23505");
    EXPECT_FALSE(error.connection_lost());

    EXPECT_THROW(transaction->execute("SELECT 1", {}), std::logic_error);
    EXPECT_THROW(transaction->commit(), std::logic_error);
  }
  EXPECT_EQ(count_items(), 0);
}

TEST_F(DatabaseTest, RollsBackWithoutCommit) {
  insert_item(1);
  std::int32_t pid = 0;
  {
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    pid = backend_pid(*transaction);
    transaction->execute("UPDATE items SET quantity = 5 WHERE id = 1", {});
  }
  // 抜けた時点でロックが外れ、ほかの接続を待たせない
  const Result result =
    run(*other_, "SELECT quantity FROM items FOR UPDATE NOWAIT", {});
  EXPECT_EQ(result.rows.at(0).at(0).get<std::int32_t>(), 0);
  // 取り消しただけなら、同じ接続を使い続ける
  EXPECT_EQ(backend_pid(*connection_->begin()), pid);
}

TEST_F(DatabaseTest, CannotCommitAfterUnreadableResult) {
  {
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    EXPECT_THROW(
      transaction->execute(
        "INSERT INTO items (id) VALUES (1) RETURNING true", {}
      ),
      ValueError
    );
    EXPECT_THROW(transaction->commit(), std::logic_error);
  }
  EXPECT_EQ(count_items(), 0);
}

TEST_F(DatabaseTest, RollsBackWhenCommitFails) {
  run(
    *connection_,
    "ALTER TABLE items ADD UNIQUE (quantity) DEFERRABLE INITIALLY DEFERRED", {}
  );
  const std::unique_ptr<Transaction> transaction = connection_->begin();
  transaction->execute(
    "INSERT INTO items (id, quantity) VALUES (1, 5), (2, 5)", {}
  );
  const Error error = catch_error([&] { transaction->commit(); });
  EXPECT_EQ(error.sqlstate(), "23505");
  EXPECT_FALSE(error.connection_lost());
  EXPECT_EQ(count_items(), 0);
}

TEST_F(DatabaseTest, RejectsSqlThatEndsTransaction) {
  {
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    EXPECT_THROW(transaction->execute("ROLLBACK", {}), std::logic_error);
  }
  EXPECT_EQ(count_items(), 0);
}

TEST_F(DatabaseTest, RejectsSqlThatChainsTransaction) {
  for (const std::string sql : {"COMMIT AND CHAIN", "ROLLBACK AND CHAIN"}) {
    SCOPED_TRACE(sql);
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    EXPECT_THROW(transaction->execute(sql, {}), std::logic_error);
    EXPECT_THROW(transaction->commit(), std::logic_error);
  }
}

TEST_F(DatabaseTest, TransactionOutlivesConnection) {
  {
    const std::unique_ptr<Transaction> transaction =
      connect(make_options())->begin();
    transaction->execute("INSERT INTO items (id) VALUES (1)", {});
    transaction->commit();
  }
  {
    const std::unique_ptr<Transaction> transaction =
      connect(make_options())->begin();
    transaction->execute("INSERT INTO items (id) VALUES (2)", {});
  }
  EXPECT_EQ(count_items(), 1);
}

TEST_F(DatabaseTest, RejectsNestedTransaction) {
  const std::unique_ptr<Transaction> transaction = connection_->begin();
  EXPECT_THROW((void)connection_->begin(), std::logic_error);
  // 始められなかった begin は、先のトランザクションに影響しない
  transaction->execute("INSERT INTO items (id) VALUES (1)", {});
  transaction->commit();
  EXPECT_EQ(count_items(), 1);
}

TEST_F(DatabaseTest, WaitsForRowLock) {
  insert_item(1);
  const std::string lock = "SELECT quantity FROM items WHERE id = 1 FOR UPDATE";
  const std::unique_ptr<Transaction> first = connection_->begin();
  first->execute(lock, {});
  first->execute("UPDATE items SET quantity = 5 WHERE id = 1", {});

  const std::unique_ptr<Connection> waiting = connect(make_options());
  const std::unique_ptr<Transaction> second = waiting->begin();
  const std::int32_t pid = backend_pid(*second);
  std::optional<std::int32_t> quantity;
  std::string failure;
  std::jthread thread([&] {
    try {
      quantity = second->execute(lock, {}).rows.at(0).at(0).get<std::int32_t>();
    } catch (const std::exception& error) {
      failure = error.what();
    }
  });
  const bool blocked = wait_until_blocked(pid);
  first->commit();
  thread.join();

  EXPECT_TRUE(blocked);
  EXPECT_EQ(failure, "");
  // 待ったあとに、確定した値を読む
  EXPECT_EQ(quantity, 5);
}

TEST_F(DatabaseTest, FailsWhenLockTimesOut) {
  insert_item(1);
  const std::string lock = "SELECT id FROM items WHERE id = 1 FOR UPDATE";
  const std::unique_ptr<Transaction> first = connection_->begin();
  first->execute(lock, {});

  const std::unique_ptr<Transaction> second = other_->begin();
  const SteadyClock::time_point start = SteadyClock::now();
  const Error error = catch_error([&] { second->execute(lock, {}); });
  const SteadyClock::duration elapsed = SteadyClock::now() - start;

  EXPECT_EQ(error.sqlstate(), "55P03");
  EXPECT_FALSE(error.connection_lost());
  EXPECT_GE(elapsed, 5s);
  EXPECT_LT(elapsed, kGuard);
}

void expect_session_settings(Transaction& transaction) {
  const Result result = transaction.execute(
    "SELECT current_setting('lock_timeout'), "
    "current_setting('statement_timeout'), "
    "current_setting('idle_in_transaction_session_timeout'), "
    "current_setting('synchronous_commit'), "
    "current_setting('transaction_isolation')",
    {}
  );
  const Row& row = result.rows.at(0);
  EXPECT_EQ(row.at(0).get<std::string>(), "5s");
  EXPECT_EQ(row.at(1).get<std::string>(), "10s");
  EXPECT_EQ(row.at(2).get<std::string>(), "30s");
  EXPECT_EQ(row.at(3).get<std::string>(), "off");
  EXPECT_EQ(row.at(4).get<std::string>(), "read committed");
}

TEST_F(DatabaseTest, ReconnectsAfterConnectionIsLostInTransaction) {
  const std::string insert = "INSERT INTO items (id) VALUES ($1)";
  std::int32_t lost_pid = 0;
  {
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    expect_session_settings(*transaction);
    lost_pid = backend_pid(*transaction);
    transaction->execute(insert, {std::int64_t{1}});
    ASSERT_NO_FATAL_FAILURE(terminate(lost_pid));

    const Error error =
      catch_error([&] { transaction->execute(insert, {std::int64_t{2}}); });
    EXPECT_TRUE(error.connection_lost());
    EXPECT_THROW(transaction->commit(), std::logic_error);
  }

  const std::unique_ptr<Transaction> transaction = connection_->begin();
  EXPECT_NE(backend_pid(*transaction), lost_pid);
  expect_session_settings(*transaction);
  // 前の接続で用意した SQL も、用意し直して使える
  transaction->execute(insert, {std::int64_t{3}});
  transaction->commit();
  EXPECT_EQ(count_items(), 1);
}

TEST_F(DatabaseTest, ReconnectsAfterIdleConnectionIsLost) {
  std::int32_t pid = 0;
  {
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    pid = backend_pid(*transaction);
    transaction->commit();
  }
  ASSERT_NO_FATAL_FAILURE(terminate(pid));

  const Error error = catch_error([&] { (void)connection_->begin(); });
  EXPECT_TRUE(error.connection_lost());

  insert_item(1);
  EXPECT_EQ(count_items(), 1);
}

TEST_F(DatabaseTest, ReportsConnectionLostDuringCommit) {
  const std::unique_ptr<Transaction> transaction = connection_->begin();
  transaction->execute("INSERT INTO items (id) VALUES (1)", {});
  ASSERT_NO_FATAL_FAILURE(terminate(backend_pid(*transaction)));

  const Error error = catch_error([&] { transaction->commit(); });
  EXPECT_TRUE(error.connection_lost());
  EXPECT_NE(
    std::string_view(error.what()).find("分からない"), std::string_view::npos
  );
  EXPECT_EQ(count_items(), 0);
}

TEST_F(DatabaseTest, PreparesEachStatementOnce) {
  const std::string sql = "SELECT $1";
  const auto count_prepared = [](Transaction& transaction) {
    return transaction
      .execute(
        "SELECT count(*) FROM pg_prepared_statements "
        "WHERE statement = 'SELECT $1'",
        {}
      )
      .rows.at(0)
      .at(0)
      .get<std::int64_t>();
  };
  {
    // 取り消しても、用意したものは残る
    const std::unique_ptr<Transaction> transaction = connection_->begin();
    transaction->execute(sql, {1});
  }
  const std::unique_ptr<Transaction> transaction = connection_->begin();
  transaction->execute(sql, {2});
  EXPECT_EQ(count_prepared(*transaction), 1);
  // 引数の型が違えば、別に用意する
  EXPECT_EQ(
    transaction->execute(sql, {"x"}).rows.at(0).at(0).get<std::string>(), "x"
  );
  EXPECT_EQ(count_prepared(*transaction), 2);
}

TEST_F(DatabaseTest, HidesValuesInErrors) {
  const std::unique_ptr<Transaction> transaction = connection_->begin();
  const Error error = catch_error([&] {
    transaction->execute("SELECT $1::int", {"secret-value"});
  });
  EXPECT_EQ(error.sqlstate(), "22P02");
  EXPECT_EQ(
    std::string_view(error.what()).find("secret-value"), std::string_view::npos
  ) << error.what();
}

TEST(ConnectTest, IgnoresHostAddressInEnvironment) {
  // このアドレスで待つ PostgreSQL はないので、使われると失敗する
  // NOLINTNEXTLINE(concurrency-mt-unsafe): ほかのスレッドはない
  ASSERT_EQ(::setenv("PGHOSTADDR", "127.0.0.1", 1), 0);
  EXPECT_NO_THROW((void)connect(make_options()));
  // NOLINTNEXTLINE(concurrency-mt-unsafe): ほかのスレッドはない
  ASSERT_EQ(::unsetenv("PGHOSTADDR"), 0);
}

TEST_F(DatabaseTest, ConnectsWithSpecialCharactersInPassword) {
  run(*connection_, "DROP ROLE IF EXISTS quoted", {});
  run(
    *connection_, R"(CREATE ROLE quoted LOGIN PASSWORD 'a''b\ c'' host=''x')",
    {}
  );
  ConnectionOptions options = make_options();
  options.user = "quoted";
  options.password = R"(a'b\ c' host='x)";
  EXPECT_NO_THROW((void)connect(options));
}

TEST(ConnectTest, ReportsRejectionWithoutPassword) {
  ConnectionOptions wrong_password = make_options();
  wrong_password.password = "wrong-password";
  ConnectionOptions wrong_database = make_options();
  wrong_database.database = "missing";
  for (const ConnectionOptions& options : {wrong_password, wrong_database}) {
    SCOPED_TRACE(options.database);
    const Error error = catch_error([&] { (void)connect(options); });
    EXPECT_TRUE(error.connection_lost());
    const std::string message = error.what();
    EXPECT_NE(message.find("サーバーに断られた"), std::string::npos) << message;
    EXPECT_EQ(message.find(options.password), std::string::npos);
  }
}

}  // namespace
}  // namespace ghost::db
