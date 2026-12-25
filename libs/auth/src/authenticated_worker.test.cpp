#include "ghost/auth/authenticated_worker.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <list>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/server/endpoint_injection.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::auth {
namespace {

using namespace std::chrono_literals;
using TimePoint = sim::Clock::TimePoint;
using Events = std::vector<std::string>;
using WorkResult = std::variant<std::string, http::Error>;

constexpr TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2} + 3h;

// 読むたびに 1 時間進む時刻。2 回読むと、値が変わる。
class SteppingClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow + 1h * reads_++; }
  [[nodiscard]] int reads() const { return reads_; }

 private:
  mutable int reads_ = 0;
};

// 起きたことを順に記録する接続。どの SQL にも expires_at だけの 1 行を返し、
// 値がなければ 1 行も返さない。
class RecordingConnection final : public db::Connection {
 public:
  RecordingConnection(Events& events, std::optional<TimePoint> expires_at)
      : events_(events), expires_at_(expires_at) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    events_.emplace_back("begin");
    return std::make_unique<RecordingTransaction>(*this);
  }

 private:
  class RecordingTransaction final : public db::Transaction {
   public:
    explicit RecordingTransaction(RecordingConnection& connection)
        : connection_(connection) {}
    ~RecordingTransaction() override {
      if (!committed_) {
        connection_.events_.emplace_back("rollback");
      }
    }

    RecordingTransaction(const RecordingTransaction&) = delete;
    RecordingTransaction& operator=(const RecordingTransaction&) = delete;
    RecordingTransaction(RecordingTransaction&&) = delete;
    RecordingTransaction& operator=(RecordingTransaction&&) = delete;

    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      connection_.events_.emplace_back("sql");
      if (!connection_.expires_at_) {
        return {};
      }
      return {.rows = {{*connection_.expires_at_}}};
    }
    void commit() override {
      committed_ = true;
      connection_.events_.emplace_back("commit");
    }

   private:
    RecordingConnection& connection_;
    bool committed_ = false;
  };

  Events& events_;
  std::optional<TimePoint> expires_at_;
};

class AuthenticatedWorkerTest : public ::testing::Test {
 protected:
  // 認証と work を動かし、次の処理まで進めた結果を返す。
  template <typename Work>
  server::Step run(const std::optional<std::string>& authorization, Work work) {
    auto exchange = std::make_shared<server::Exchange>();
    if (authorization) {
      exchange->request.headers = {{"authorization", *authorization}};
    }
    const server::Offload offload = on_authenticated_worker(
        server::WorkerGroup::kContention, exchange, clock_, std::move(work),
        [this](std::string value) -> server::Step {
          events_.emplace_back("then");
          return http::Response{.body = std::move(value)};
        });
    EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
    RecordingConnection connection(events_, expires_at_);
    return offload.work(connection)();
  }

  Events events_;
  SteppingClock clock_;
  std::optional<TimePoint> expires_at_ = kNow + 1ms;
};

// Wait ではなく、すぐに返した応答を確かめる。
void expect_error(const server::Step& step, int status,
                  const std::string& code) {
  const auto* response = std::get_if<http::Response>(&step.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, status);
  EXPECT_EQ(nlohmann::json::parse(response->body)["error"]["code"], code);
  if (status == 401) {
    ASSERT_EQ(response->headers.size(), 1);
    EXPECT_EQ(response->headers.at(0).name, "WWW-Authenticate");
    EXPECT_EQ(response->headers.at(0).value, "Bearer");
  }
}

TEST_F(AuthenticatedWorkerTest, CommitsWorkBeforeThen) {
  Authenticated received{};
  const server::Step step = run("Bearer user-123",
                                [&](db::Transaction& transaction,
                                    const Authenticated& caller) -> WorkResult {
                                  events_.emplace_back("work");
                                  transaction.execute("", {});
                                  received = caller;
                                  return "done";
                                });
  const auto* response = std::get_if<http::Response>(&step.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->body, "done");
  EXPECT_EQ(received.user_id, 123);
  EXPECT_TRUE(received.now == kNow);
  EXPECT_EQ(clock_.reads(), 1);
  EXPECT_EQ(events_, Events({"begin", "sql", "work", "sql", "commit", "then"}));
}

TEST_F(AuthenticatedWorkerTest, RejectsBeforeWork) {
  const auto work = [this](db::Transaction&,
                           const Authenticated&) -> WorkResult {
    events_.emplace_back("work");
    return http::Error{.status = 400, .code = "invalid", .message = "invalid"};
  };
  // 形式の誤りは、DB を読まずに分かる
  ASSERT_NO_FATAL_FAILURE(
      expect_error(run(std::nullopt, work), 401, "unauthorized"));
  ASSERT_NO_FATAL_FAILURE(
      expect_error(run("Bearer user-0", work), 401, "unauthorized"));
  EXPECT_EQ(events_, Events({"begin", "rollback", "begin", "rollback"}));

  events_.clear();
  expires_at_ = std::nullopt;
  ASSERT_NO_FATAL_FAILURE(
      expect_error(run("Bearer user-123", work), 401, "unauthorized"));
  EXPECT_EQ(events_, Events({"begin", "sql", "rollback"}));

  events_.clear();
  expires_at_ = kNow;
  ASSERT_NO_FATAL_FAILURE(
      expect_error(run("Bearer user-123", work), 401, "token_expired"));
  EXPECT_EQ(events_, Events({"begin", "sql", "rollback"}));
}

TEST_F(AuthenticatedWorkerTest, RollsBackWhenWorkReturnsError) {
  const server::Step step =
      run("Bearer user-123",
          [this](db::Transaction&, const Authenticated&) -> WorkResult {
            events_.emplace_back("work");
            return http::Error{
                .status = 409, .code = "conflict", .message = "conflict"};
          });
  ASSERT_NO_FATAL_FAILURE(expect_error(step, 409, "conflict"));
  EXPECT_EQ(events_, Events({"begin", "sql", "work", "rollback"}));
}

TEST_F(AuthenticatedWorkerTest, RollsBackWhenWorkThrows) {
  const auto work = [](db::Transaction&, const Authenticated&) -> WorkResult {
    throw std::runtime_error("失敗");
  };
  EXPECT_THROW((void)run("Bearer user-123", work), std::runtime_error);
  EXPECT_EQ(events_, Events({"begin", "sql", "rollback"}));
}

// DB の障害を設定して、最後の応答まで進める。
class DatabaseFaultTest : public AuthenticatedWorkerTest {
 protected:
  using Arguments = std::variant<int, http::Error>;

  void change(const sim::TargetChange& change) {
    ASSERT_EQ(injection_.change_target(server::kDatabaseTarget, change),
              sim::ChangeResult::kChanged);
  }

  // 1 件のリクエストを最後まで進める。ワーカーに渡すこと、ループで待つこと、
  // work と validate を呼んだことも、順に記録する。
  http::Response send(const std::string& authorization = "Bearer user-123") {
    events_.clear();
    // 1 件ごとに、同じ時刻から始める
    const SteppingClock& clock = clocks_.emplace_back();
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {{"authorization", authorization}};
    injected_ =
        std::make_shared<server::EndpointInjection>(injection_, "GET /");
    exchange->injection = injected_;
    server::Step step = on_authenticated_worker(
        server::WorkerGroup::kContention, exchange, clock,
        [this]() -> Arguments {
          events_.emplace_back("validate");
          return arguments_;
        },
        [this](db::Transaction& transaction, const Authenticated& caller,
               int argument) -> WorkResult {
          events_.emplace_back("work");
          transaction.execute("", {});
          EXPECT_EQ(caller.user_id, 123);
          EXPECT_TRUE(caller.now == kNow);
          EXPECT_EQ(argument, 7);
          return work_result_;
        },
        [this](std::string value) -> server::Step {
          events_.emplace_back("then");
          return http::Response{.body = std::move(value)};
        });
    RecordingConnection connection(events_, expires_at_);
    while (true) {
      if (auto* response = std::get_if<http::Response>(&step.action)) {
        return std::move(*response);
      }
      if (auto* wait = std::get_if<server::Wait>(&step.action)) {
        events_.emplace_back(
            "wait " +
            std::to_string(
                std::chrono::round<std::chrono::milliseconds>(wait->delay)
                    .count()));
        step = server::Next(std::move(wait->next))();
        continue;
      }
      auto offload = std::get<server::Offload>(std::move(step.action));
      EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
      events_.emplace_back("worker");
      step = offload.work(connection)();
    }
  }

  [[nodiscard]] std::int64_t remaining() const {
    return injection_.fail_next(server::kDatabaseTarget);
  }

  Arguments arguments_ = 7;
  WorkResult work_result_ = "done";
  std::list<SteppingClock> clocks_;
  sim::Random random_;
  sim::Injection injection_{
      random_, {{"GET /", {}}}, {{std::string(server::kDatabaseTarget), {}}}};
  // 最後に送ったリクエストの注入
  std::shared_ptr<server::EndpointInjection> injected_;
};

const Events kWithoutDelay = {"worker", "begin", "sql",    "validate",
                              "work",   "sql",   "commit", "then"};

TEST_F(DatabaseFaultTest, KeepsOneTransactionWithoutDelay) {
  const auto response = send();
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.body, "done");
  EXPECT_EQ(events_, kWithoutDelay);
  EXPECT_FALSE(injected_->has_database_error());
}

TEST_F(DatabaseFaultTest, FailsWithoutWork) {
  ASSERT_NO_FATAL_FAILURE(change({.fail_next = 1}));
  ASSERT_NO_FATAL_FAILURE(expect_error(send(), 500, "internal_error"));
  EXPECT_EQ(events_,
            Events({"worker", "begin", "sql", "validate", "rollback"}));
  EXPECT_TRUE(injected_->has_database_error());

  EXPECT_EQ(send().status, 200);
  EXPECT_EQ(events_, kWithoutDelay);
}

// 接続とワーカーを返してから待ち、待ったあとに、新しいトランザクションで続ける
TEST_F(DatabaseFaultTest, WaitsOutsideTransactionAndWorker) {
  ASSERT_NO_FATAL_FAILURE(change({.min_delay = 50ms, .max_delay = 50ms}));
  EXPECT_EQ(send().body, "done");
  EXPECT_EQ(clocks_.back().reads(), 1);
  EXPECT_EQ(events_,
            Events({"worker", "begin", "sql", "validate", "rollback", "wait 50",
                    "worker", "begin", "work", "sql", "commit", "then"}));

  work_result_ =
      http::Error{.status = 409, .code = "conflict", .message = "conflict"};
  ASSERT_NO_FATAL_FAILURE(expect_error(send(), 409, "conflict"));
  EXPECT_EQ(events_,
            Events({"worker", "begin", "sql", "validate", "rollback", "wait 50",
                    "worker", "begin", "work", "sql", "rollback"}));
}

TEST_F(DatabaseFaultTest, WaitsBeforeFailure) {
  ASSERT_NO_FATAL_FAILURE(
      change({.min_delay = 50ms, .max_delay = 50ms, .fail_next = 1}));
  ASSERT_NO_FATAL_FAILURE(expect_error(send(), 500, "internal_error"));
  EXPECT_EQ(events_, Events({"worker", "begin", "sql", "validate", "rollback",
                             "wait 50"}));
  EXPECT_TRUE(injected_->has_database_error());
}

TEST_F(DatabaseFaultTest, DrawsOncePerRequest) {
  ASSERT_NO_FATAL_FAILURE(change({.fail_next = 5}));
  static_cast<void>(send());
  EXPECT_EQ(remaining(), 4);
  ASSERT_NO_FATAL_FAILURE(change({.min_delay = 1ms, .max_delay = 1ms}));
  static_cast<void>(send());
  EXPECT_EQ(remaining(), 3);
}

TEST_F(DatabaseFaultTest, DoesNotApplyToRejectedRequests) {
  ASSERT_NO_FATAL_FAILURE(
      change({.min_delay = 50ms, .max_delay = 50ms, .fail_next = 1}));
  // 401 は、検査より先に返す
  arguments_ =
      http::Error{.status = 400, .code = "invalid", .message = "invalid"};
  ASSERT_NO_FATAL_FAILURE(expect_error(send("Bearer x"), 401, "unauthorized"));
  EXPECT_EQ(events_, Events({"worker", "begin", "rollback"}));
  ASSERT_NO_FATAL_FAILURE(expect_error(send(), 400, "invalid"));
  EXPECT_EQ(events_,
            Events({"worker", "begin", "sql", "validate", "rollback"}));
  EXPECT_FALSE(injected_->has_database_error());
  EXPECT_EQ(remaining(), 1);
}

}  // namespace
}  // namespace ghost::auth
