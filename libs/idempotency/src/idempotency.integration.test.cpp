#include "ghost/idempotency/idempotency.hpp"

#include <gtest/gtest.h>

#include <array>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/error.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::idempotency {
namespace {

using namespace std::chrono_literals;
using TimePoint = sim::Clock::TimePoint;
using Started = std::variant<Registration, http::Error>;
using Finished = std::variant<http::Response, http::Error>;

constexpr TimePoint kNow =
    std::chrono::sys_days{2026y / 1 / 2} + 3h + 4min + 5s + 678ms;
constexpr TimePoint kFar = std::chrono::sys_days{2099y / 12 / 31};

// キーの順と空白がふつうの JSON と違う本文。解析し直すと、同じ本文にならない
const std::string kBody = "{ \"b\":1,\n  \"a\" : [2, 1.0], \"名前\": \"剣\"} ";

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

server::Exchange make_exchange(const std::string& body = "{}",
                               const std::string& path = "/v1/things/1",
                               const std::string& method = "POST") {
  server::Exchange exchange;
  exchange.request.method = method;
  exchange.request.path = path;
  exchange.request.body = body;
  exchange.pattern = "/v1/things/{id}";
  return exchange;
}

Started start(db::Connection& connection, const std::string& key,
              TimePoint now = kNow,
              const server::Exchange& exchange = make_exchange(),
              std::int64_t user_id = 1) {
  const auto transaction = connection.begin();
  auto result = register_key(*transaction, user_id, key, exchange, now);
  if (!std::holds_alternative<http::Error>(result)) {
    transaction->commit();
  }
  return result;
}

// 登録できていなければ、例外でテストが失敗する。
Attempt attempt_of(const Started& started) {
  return std::get<Attempt>(std::get<Registration>(started));
}

// 結果を 1 語で表す。registered、replayed、エラーなら code。
std::string outcome(const Started& started) {
  if (const auto* error = std::get_if<http::Error>(&started)) {
    return std::to_string(error->status) + " " + error->code;
  }
  return std::holds_alternative<Attempt>(std::get<Registration>(started))
             ? "registered"
             : "replayed";
}

http::Response success() {
  return {.status = 201, .content_type = "application/json", .body = kBody};
}

// ユーザー 1 のレベルを 1 上げてから、result を返す本来の処理。
Work level_up(Finished result = success()) {
  return [result = std::move(result)](db::Transaction& transaction) {
    transaction.execute("UPDATE users SET level = level + 1 WHERE id = 1", {});
    return result;
  };
}

class IdempotencyDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    run("TRUNCATE users, idempotency_keys", {});
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES (1, 'a', 1, $1, $2, $2)",
        {kNow, kFar});
  }

  // 1 つの SQL だけのトランザクションを確定し、結果を返す。
  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  std::int32_t level() {
    return run("SELECT level FROM users WHERE id = 1", {})
        .rows.at(0)
        .at(0)
        .get<std::int32_t>();
  }

  // 記録のすべての列を文字列にしたもの。user_id とキーの順に並べる。
  std::vector<std::string> records() {
    std::vector<std::string> texts;
    for (const db::Row& row : run("SELECT i::text FROM idempotency_keys AS i "
                                  "ORDER BY user_id, key",
                                  {})
                                  .rows) {
      texts.push_back(row.at(0).get<std::string>());
    }
    return texts;
  }

  void complete(const Attempt& attempt) {
    EXPECT_TRUE(std::holds_alternative<http::Response>(
        run_registered(*connection_, attempt, level_up())));
  }

  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(IdempotencyDatabaseTest, ReplaysSameBytesWithoutWork) {
  const Attempt attempt = attempt_of(start(*connection_, "k"));
  const auto finished = run_registered(*connection_, attempt, level_up());
  EXPECT_EQ(std::get<http::Response>(finished).status, 201);
  EXPECT_EQ(std::get<http::Response>(finished).body, kBody);

  const auto again = start(*connection_, "k");
  ASSERT_EQ(outcome(again), "replayed");
  const auto& response =
      std::get<http::Response>(std::get<Registration>(again));
  EXPECT_EQ(response.status, 201);
  EXPECT_EQ(response.body, kBody);
  EXPECT_EQ(response.content_type, http::json_response(200, {}).content_type);
  EXPECT_TRUE(response.headers.empty());
  EXPECT_EQ(level(), 2);
}

TEST_F(IdempotencyDatabaseTest, StoresEndpointPattern) {
  attempt_of(start(*connection_, "k"));
  EXPECT_EQ(run("SELECT endpoint FROM idempotency_keys", {})
                .rows.at(0)
                .at(0)
                .get<std::string>(),
            "POST /v1/things/{id}");
}

TEST_F(IdempotencyDatabaseTest, RejectsDifferentRequestBeforeInUse) {
  const std::vector<server::Exchange> others = {
      make_exchange("{ }"), make_exchange("{}", "/v1/things/2"),
      make_exchange("{}", "/v1/things/1", "PUT")};
  const Attempt attempt = attempt_of(start(*connection_, "k"));
  EXPECT_EQ(outcome(start(*connection_, "k")), "409 idempotency_key_in_use");
  for (const auto& other : others) {
    EXPECT_EQ(outcome(start(*connection_, "k", kNow, other)),
              "422 idempotency_key_mismatch");
  }
  complete(attempt);
  const auto before = records();
  for (const auto& other : others) {
    EXPECT_EQ(outcome(start(*connection_, "k", kNow, other)),
              "422 idempotency_key_mismatch");
  }
  EXPECT_EQ(records(), before);
}

TEST_F(IdempotencyDatabaseTest, ForgetsCompletedKeyAfterExactly24Hours) {
  const Attempt first = attempt_of(start(*connection_, "k"));
  complete(first);
  EXPECT_EQ(outcome(start(*connection_, "k", kNow + 24h - 1ms)), "replayed");

  // 取り直すと、違うリクエストにも使え、期限も数え直す
  const auto other = make_exchange("{ }");
  const Attempt second =
      attempt_of(start(*connection_, "k", kNow + 24h, other));
  EXPECT_NE(second.attempt_id, first.attempt_id);
  EXPECT_EQ(outcome(start(*connection_, "k", kNow + 24h, other)),
            "409 idempotency_key_in_use");
  complete(second);
  EXPECT_EQ(outcome(start(*connection_, "k", kNow + 48h - 1ms, other)),
            "replayed");
  EXPECT_EQ(level(), 3);
}

TEST_F(IdempotencyDatabaseTest, KeepsUnfinishedKeyAfter24Hours) {
  const Attempt attempt = attempt_of(start(*connection_, "k"));
  EXPECT_EQ(outcome(start(*connection_, "k", kNow + 48h)),
            "409 idempotency_key_in_use");
  complete(attempt);
}

TEST_F(IdempotencyDatabaseTest, SeparatesKeysOfUsers) {
  complete(attempt_of(start(*connection_, "k")));
  const auto other = make_exchange("{ }");
  const Attempt attempt = attempt_of(start(*connection_, "k", kNow, other, 2));
  EXPECT_EQ(outcome(start(*connection_, "k")), "replayed");
  EXPECT_EQ(outcome(start(*connection_, "k", kNow, other, 2)),
            "409 idempotency_key_in_use");
  release(*connection_, attempt);
  EXPECT_EQ(outcome(start(*connection_, "k")), "replayed");
}

// 前の処理は、同じキーの新しい登録に触れない
TEST_F(IdempotencyDatabaseTest, OldAttemptCannotTouchNewRegistration) {
  for (const bool expired : {true, false}) {
    SCOPED_TRACE(expired ? "期限を過ぎた" : "処理の途中で消えた");
    SetUp();
    const Attempt old_attempt = attempt_of(start(*connection_, "k"));
    if (expired) {
      complete(old_attempt);
    }
    if (!expired) {
      run("DELETE FROM idempotency_keys", {});
    }
    const Attempt new_attempt =
        attempt_of(start(*connection_, "k", kNow + 24h));
    const auto before = records();
    const std::int32_t level_before = level();

    EXPECT_THROW((void)run_registered(*connection_, old_attempt, level_up()),
                 std::runtime_error);
    EXPECT_EQ(records(), before);
    EXPECT_EQ(level(), level_before);
    release(*connection_, old_attempt);
    EXPECT_EQ(records(), before);

    complete(new_attempt);
    EXPECT_EQ(outcome(start(*connection_, "k", kNow + 24h)), "replayed");
    EXPECT_EQ(level(), level_before + 1);
  }
}

TEST_F(IdempotencyDatabaseTest, CompletedAttemptCannotRunOrBeReleased) {
  const Attempt attempt = attempt_of(start(*connection_, "k"));
  complete(attempt);
  const auto before = records();
  EXPECT_THROW((void)run_registered(*connection_, attempt, level_up()),
               std::runtime_error);
  release(*connection_, attempt);
  EXPECT_EQ(records(), before);
  EXPECT_EQ(level(), 2);
}

TEST_F(IdempotencyDatabaseTest, UndoesWorkWhenRecordsAreClearedDuringWork) {
  const Attempt attempt = attempt_of(start(*connection_, "k"));
  const auto admin = connect();
  EXPECT_THROW((void)run_registered(*connection_, attempt,
                                    [&](db::Transaction& transaction) {
                                      auto result = level_up()(transaction);
                                      const auto clearing = admin->begin();
                                      clear(*clearing);
                                      clearing->commit();
                                      return result;
                                    }),
               std::runtime_error);
  EXPECT_TRUE(records().empty());
  EXPECT_EQ(level(), 1);
}

TEST_F(IdempotencyDatabaseTest, FailedWorkCanBeRetriedWithSameKey) {
  struct Failure : std::exception {};
  const auto result = run_registered(
      *connection_, attempt_of(start(*connection_, "k")),
      level_up(http::Error{.status = 409, .code = "sold_out", .message = "x"}));
  EXPECT_EQ(std::get<http::Error>(result).code, "sold_out");
  EXPECT_TRUE(records().empty());

  EXPECT_THROW(
      (void)run_registered(*connection_, attempt_of(start(*connection_, "k")),
                           [](db::Transaction& transaction) -> Finished {
                             level_up()(transaction);
                             throw Failure();
                           }),
      Failure);
  EXPECT_TRUE(records().empty());

  // SQL の失敗のあとも、同じ接続で消せる
  EXPECT_THROW(
      (void)run_registered(*connection_, attempt_of(start(*connection_, "k")),
                           [](db::Transaction& transaction) -> Finished {
                             transaction.execute("SELECT 1 / 0", {});
                             return success();
                           }),
      db::Error);
  EXPECT_EQ(level(), 1);

  complete(attempt_of(start(*connection_, "k")));
  EXPECT_EQ(level(), 2);
}

TEST_F(IdempotencyDatabaseTest, ReleasedKeyCanBeRegisteredAgain) {
  release(*connection_, attempt_of(start(*connection_, "k")));
  EXPECT_EQ(outcome(start(*connection_, "k")), "registered");
}

TEST_F(IdempotencyDatabaseTest, RejectsResponseThatCannotBeReplayed) {
  std::array<http::Response, 5> responses;
  responses.fill(success());
  responses.at(0).status = 199;
  responses.at(1).status = 300;
  responses.at(2).status = 409;
  responses.at(3).content_type = "text/plain";
  responses.at(4).headers = {{"ETag", "\"a\""}};
  for (std::size_t i = 0; i < responses.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_THROW(
        (void)run_registered(*connection_, attempt_of(start(*connection_, "k")),
                             level_up(responses.at(i))),
        std::logic_error);
    EXPECT_TRUE(records().empty());
    EXPECT_EQ(level(), 1);
  }
}

// 次のどちらかで、接続が切れたように見せる。
// 最初のトランザクションの確定か、2 つ目のトランザクションの開始。
class LosingConnection final : public db::Connection {
 public:
  enum class Fault : std::uint8_t { kBeforeCommit, kAfterCommit, kSecondBegin };

  LosingConnection(db::Connection& real, Fault fault)
      : real_(real), fault_(fault) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    ++begins_;
    if (begins_ == 1 && fault_ != Fault::kSecondBegin) {
      return std::make_unique<LosingTransaction>(real_.begin(), fault_);
    }
    if (begins_ == 2 && fault_ == Fault::kSecondBegin) {
      throw db::Error("lost", "", true);
    }
    return real_.begin();
  }

 private:
  class LosingTransaction final : public db::Transaction {
   public:
    LosingTransaction(std::unique_ptr<db::Transaction> real, Fault fault)
        : real_(std::move(real)), fault_(fault) {}
    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& params) override {
      return real_->execute(sql, params);
    }
    void commit() override {
      if (fault_ == Fault::kAfterCommit) {
        real_->commit();
      }
      throw db::Error("lost", "", true);
    }

   private:
    std::unique_ptr<db::Transaction> real_;
    const Fault fault_;
  };

  db::Connection& real_;
  const Fault fault_;
  int begins_ = 0;
};

TEST_F(IdempotencyDatabaseTest, KeepsRecordOnlyIfUnknownCommitSucceeded) {
  LosingConnection undone(*connection_, LosingConnection::Fault::kBeforeCommit);
  EXPECT_THROW((void)run_registered(
                   undone, attempt_of(start(*connection_, "k")), level_up()),
               db::Error);
  EXPECT_EQ(level(), 1);

  LosingConnection done(*connection_, LosingConnection::Fault::kAfterCommit);
  EXPECT_THROW((void)run_registered(done, attempt_of(start(*connection_, "k")),
                                    level_up()),
               db::Error);
  EXPECT_EQ(level(), 2);
  EXPECT_EQ(outcome(start(*connection_, "k")), "replayed");
}

TEST_F(IdempotencyDatabaseTest, FailedReleaseKeepsOriginalFailure) {
  struct Failure : std::exception {};
  const auto fault = LosingConnection::Fault::kSecondBegin;
  LosingConnection first(*connection_, fault);
  const auto result = run_registered(
      first, attempt_of(start(*connection_, "a")),
      level_up(http::Error{.status = 409, .code = "sold_out", .message = "x"}));
  EXPECT_EQ(std::get<http::Error>(result).code, "sold_out");

  LosingConnection second(*connection_, fault);
  EXPECT_THROW((void)run_registered(
                   second, attempt_of(start(*connection_, "b")),
                   [](db::Transaction&) -> Finished { throw Failure(); }),
               Failure);

  // 消せなかったので、処理中のまま残る
  EXPECT_EQ(outcome(start(*connection_, "a")), "409 idempotency_key_in_use");
  EXPECT_EQ(outcome(start(*connection_, "b")), "409 idempotency_key_in_use");
}

TEST_F(IdempotencyDatabaseTest, StartupDiscardsOnlyUnfinishedRecords) {
  complete(attempt_of(start(*connection_, "completed")));
  const auto completed = records();
  attempt_of(start(*connection_, "new"));
  attempt_of(start(*connection_, "old", kNow - 48h));
  ASSERT_EQ(records().size(), 3U);
  discard_unfinished(*connection_);
  EXPECT_EQ(records(), completed);
}

// 登録できなかったときも行をロックしているので、続けて読むまでに消えない
TEST_F(IdempotencyDatabaseTest, LocksRecordEvenWhenNotRegistered) {
  complete(attempt_of(start(*connection_, "k")));
  const auto transaction = connection_->begin();
  ASSERT_EQ(outcome(register_key(*transaction, 1, "k", make_exchange(), kNow)),
            "replayed");

  const auto other = connect();
  const auto deleting = other->begin();
  try {
    deleting->execute("SELECT 1 FROM idempotency_keys FOR UPDATE NOWAIT", {});
    FAIL() << "行がロックされていない";
  } catch (const db::Error& error) {
    EXPECT_EQ(error.sqlstate(), "55P03");
  }
}

TEST_F(IdempotencyDatabaseTest, OnlyOneOfConcurrentRegistrationsProceeds) {
  constexpr std::size_t kThreads = 8;
  constexpr std::size_t kRounds = 50;
  // 奇数の回は、期限の切れた記録を取り合う
  for (std::size_t round = 1; round < kRounds; round += 2) {
    complete(attempt_of(
        start(*connection_, "k" + std::to_string(round), kNow - 24h)));
  }

  std::vector<std::unique_ptr<db::Connection>> connections;
  connections.reserve(kThreads);
  for (std::size_t i = 0; i < kThreads; ++i) {
    connections.push_back(connect());
  }
  std::array<std::array<std::string, kThreads>, kRounds> outcomes;
  std::barrier barrier(static_cast<std::ptrdiff_t>(kThreads));
  {
    std::vector<std::jthread> threads;
    threads.reserve(kThreads);
    for (std::size_t i = 0; i < kThreads; ++i) {
      threads.emplace_back([&, i] {
        for (std::size_t round = 0; round < kRounds; ++round) {
          barrier.arrive_and_wait();
          try {
            outcomes.at(round).at(i) =
                outcome(start(*connections.at(i), "k" + std::to_string(round)));
          } catch (const std::exception& error) {
            outcomes.at(round).at(i) = error.what();
          }
        }
      });
    }
  }

  for (std::size_t round = 0; round < kRounds; ++round) {
    SCOPED_TRACE(round);
    std::size_t registered = 0;
    std::size_t in_use = 0;
    for (const std::string& text : outcomes.at(round)) {
      registered += text == "registered" ? 1U : 0U;
      in_use += text == "409 idempotency_key_in_use" ? 1U : 0U;
    }
    EXPECT_EQ(registered, 1U);
    EXPECT_EQ(in_use, kThreads - 1);
  }
  EXPECT_EQ(records().size(), kRounds);
}

// 認証と登録を 1 つのトランザクションにし、応答を返すまで進める
// 障害は、引く代わりに引数で決める。遅延は待たない
TEST_F(IdempotencyDatabaseTest, WorksWithAuthenticatedPrecheck) {
  class FixedClock final : public sim::Clock {
   public:
    [[nodiscard]] TimePoint now() const override { return kNow; }
  };
  const FixedClock clock;
  auto exchange = std::make_shared<server::Exchange>(make_exchange());
  exchange->request.headers = {{"Authorization", "Bearer user-1"}};
  const auto send = [&](sim::CallResult fault) {
    const server::Offload first = auth::on_authenticated_precheck(
        server::WorkerGroup::kGeneral, exchange, clock,
        [](const auth::Authenticated& /*unused*/) {
          return std::variant<std::string, http::Error>("k");
        },
        [exchange](db::Transaction& transaction,
                   const auth::Authenticated& caller, const std::string& key) {
          return register_key(transaction, caller.user_id, key, *exchange,
                              caller.now);
        },
        [fault](Registration registration) -> server::Step {
          if (auto* previous = std::get_if<http::Response>(&registration)) {
            return std::move(*previous);
          }
          return server::on_worker(
              server::WorkerGroup::kGeneral,
              [fault, attempt = std::get<Attempt>(registration)](
                  db::Connection& connection) {
                return run_registered(
                    connection, attempt,
                    [fault](db::Transaction& transaction) -> Finished {
                      if (fault != sim::CallResult::kSuccess) {
                        return http::internal_error();
                      }
                      return level_up()(transaction);
                    });
              },
              [](const Finished& finished) -> server::Step {
                if (const auto* error = std::get_if<http::Error>(&finished)) {
                  return http::error_response(*error);
                }
                return std::get<http::Response>(finished);
              });
        });
    return first.work(*connection_)();
  };
  const auto finish = [&](const server::Step& registered) {
    return std::get<http::Response>(std::get<server::Offload>(registered.action)
                                        .work(*connection_)()
                                        .action);
  };

  // 障害に当たると、キーが消え、同じキーでやり直せる
  EXPECT_EQ(finish(send(sim::CallResult::kError)).status, 500);
  EXPECT_EQ(level(), 1);

  const server::Step registered = send(sim::CallResult::kSuccess);
  const server::Step in_use = send(sim::CallResult::kSuccess);
  EXPECT_EQ(std::get<http::Response>(in_use.action).status, 409);
  EXPECT_EQ(finish(registered).body, kBody);
  const server::Step replayed = send(sim::CallResult::kSuccess);
  EXPECT_EQ(std::get<http::Response>(replayed.action).body, kBody);
  EXPECT_EQ(level(), 2);
}

}  // namespace
}  // namespace ghost::idempotency
