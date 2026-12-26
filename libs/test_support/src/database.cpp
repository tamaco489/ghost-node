#include "ghost/test_support/database.hpp"

#include <chrono>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <thread>

namespace ghost::test_support {
namespace {

// ロックを待ち始めないときに、あきらめるまでの時間
constexpr std::chrono::seconds kBlockedLimit{20};
constexpr std::chrono::milliseconds kBlockedInterval{10};

}  // namespace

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

std::unique_ptr<db::Connection> connect() {
  return db::connect(
    {.host = environment("GHOST_TEST_DB_HOST"),
     .user = environment("GHOST_TEST_DB_USER"),
     .password = environment("GHOST_TEST_DB_PASSWORD"),
     .database = environment("GHOST_TEST_SCHEMA_DB_NAME")}
  );
}

db::Result run(
  db::Connection& connection,
  const std::string& sql,
  const std::vector<db::Value>& params
) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  db::Result result = transaction->execute(sql, params);
  transaction->commit();
  return result;
}

std::int32_t backend_pid(db::Transaction& transaction) {
  return transaction.execute("SELECT pg_backend_pid()", {})
    .rows.at(0)
    .at(0)
    .get<std::int32_t>();
}

::testing::AssertionResult wait_until_blocked(std::int32_t pid) {
  const std::unique_ptr<db::Connection> observer = connect();
  const std::chrono::steady_clock::time_point deadline =
    std::chrono::steady_clock::now() + kBlockedLimit;
  while (std::chrono::steady_clock::now() < deadline) {
    const db::Result result =
      run(*observer, "SELECT cardinality(pg_blocking_pids($1))", {pid});
    if (result.rows.at(0).at(0).get<std::int32_t>() > 0) {
      return ::testing::AssertionSuccess();
    }
    std::this_thread::sleep_for(kBlockedInterval);
  }
  return ::testing::AssertionFailure()
         << "pid " << pid << " の接続が、" << kBlockedLimit.count()
         << " 秒以内にロックを待ち始めない";
}

::testing::AssertionResult blocks_until(
  const std::function<void(db::Transaction&)>& action,
  const std::function<void()>& release
) {
  const std::unique_ptr<db::Connection> waiting = connect();
  const std::unique_ptr<db::Transaction> transaction = waiting->begin();
  const std::int32_t pid = backend_pid(*transaction);
  std::string failure;
  std::jthread thread([&] {
    try {
      action(*transaction);
      transaction->commit();
    } catch (const std::exception& error) {
      failure = error.what();
    }
  });
  ::testing::AssertionResult blocked = wait_until_blocked(pid);
  release();
  thread.join();
  EXPECT_EQ(failure, "") << "ロックを待つ側の処理が、例外を投げた";
  return blocked;
}

}  // namespace ghost::test_support
