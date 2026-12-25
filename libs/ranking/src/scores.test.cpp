#include "ghost/ranking/scores.hpp"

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

namespace ghost::ranking {
namespace {

using namespace std::chrono_literals;
using Calls = std::vector<std::string>;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

constexpr std::int64_t kRankingEvent = 1;
constexpr std::int64_t kRaidEvent = 2;

class RecordingClock final : public sim::Clock {
 public:
  RecordingClock(Calls& calls, TimePoint now) : calls_(calls), now_(now) {}

  [[nodiscard]] TimePoint now() const override {
    calls_.emplace_back("clock");
    return now_;
  }

 private:
  Calls& calls_;
  TimePoint now_;
};

// 処理が読む値。
struct State {
  sim::Clock::TimePoint token_expires_at = kEnd;
  bool has_lock_row = true;
  // 呼んだユーザーの今の自己ベスト
  std::optional<std::int64_t> best_score = std::nullopt;
  std::int64_t total = 5;
  std::int64_t rank = 3;
};

// 起きたことを順に記録し、state の値を返す接続。
class FakeConnection final : public db::Connection {
 public:
  FakeConnection(Calls& calls, const State& state)
      : calls_(calls), state_(state) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : calls_(connection.calls_), state_(connection.state_) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      if (sql.find("access_token_expires_at") != std::string::npos) {
        calls_.emplace_back("authenticate");
        return {.rows = {{state_.token_expires_at}}};
      }
      if (sql.find("FOR UPDATE") != std::string::npos) {
        calls_.emplace_back("lock");
        return state_.has_lock_row ? db::Result{.rows = {{kRankingEvent}}}
                                   : db::Result{};
      }
      if (sql.starts_with("SELECT best_score")) {
        calls_.emplace_back("find");
        return state_.best_score ? db::Result{.rows = {{*state_.best_score}}}
                                 : db::Result{};
      }
      if (sql.find("count(*)") != std::string::npos) {
        calls_.emplace_back("rank");
        return {.rows = {{state_.total, state_.best_score, state_.rank}}};
      }
      if (sql.starts_with("INSERT")) {
        calls_.emplace_back("insert");
        return {};
      }
      calls_.emplace_back("update");
      return {};
    }
    void commit() override { calls_.emplace_back("commit"); }

   private:
    Calls& calls_;
    const State& state_;
  };

  Calls& calls_;
  State state_;
};

// 1 が ranking、2 が raid のイベントを読んだマスター。
class EventsConnection final : public db::Connection {
 public:
  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<Transaction>();
  }

 private:
  class Transaction final : public db::Transaction {
   public:
    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      return {.rows = {{kRankingEvent, "ランキング", "ranking", kStart, kEnd},
                       {kRaidEvent, "レイド", "raid", kStart, kEnd}}};
    }
    void commit() override {}
  };
};

master::Events make_events() {
  EventsConnection connection;
  return master::Events(connection);
}

const master::Event& ranking_event() {
  static const master::Events events = make_events();
  return events.events().at(0);
}

struct SubmitResult {
  // 送れたときは空
  std::string code;
  std::optional<ScoreSubmission> submission;
  Calls calls;
};

SubmitResult run_submit(const State& state, std::int64_t score,
                        sim::Clock::TimePoint now) {
  Calls calls;
  const RecordingClock clock(calls, now);
  FakeConnection connection(calls, state);
  const auto transaction = connection.begin();
  const auto result =
      submit_score(*transaction, ranking_event(), 2, score, clock,
                   [&calls] { calls.emplace_back("wait"); });
  SubmitResult submitted{.code = "", .submission = std::nullopt, .calls = {}};
  if (const auto* error = std::get_if<http::Error>(&result)) {
    submitted.code = error->code;
  } else {
    submitted.submission = std::get<ScoreSubmission>(result);
  }
  submitted.calls = std::move(calls);
  return submitted;
}

// 送ったあとの自己ベストと、更新したか。
using Outcome = std::optional<std::pair<std::int64_t, bool>>;

// 送れなかったときは nullopt を返す。
Outcome outcome_of(const SubmitResult& result) {
  if (!result.submission.has_value()) {
    return std::nullopt;
  }
  return std::pair{result.submission->best_score, result.submission->updated};
}

TEST(SubmitScore, InsertsFirstScoreEvenIfZero) {
  const auto result = run_submit({}, 0, kStart);
  EXPECT_EQ(outcome_of(result), Outcome(std::pair{std::int64_t{0}, true}));
  EXPECT_EQ(result.calls, Calls({"lock", "wait", "clock", "find", "insert"}));
}

TEST(SubmitScore, UpdatesOnlyWhenHigher) {
  auto result = run_submit({.best_score = 100}, 101, kStart);
  EXPECT_EQ(outcome_of(result), Outcome(std::pair{std::int64_t{101}, true}));
  EXPECT_EQ(result.calls, Calls({"lock", "wait", "clock", "find", "update"}));

  for (const std::int64_t score : {100, 99, 0}) {
    SCOPED_TRACE(score);
    result = run_submit({.best_score = 100}, score, kStart);
    EXPECT_EQ(outcome_of(result), Outcome(std::pair{std::int64_t{100}, false}));
    EXPECT_EQ(result.calls, Calls({"lock", "wait", "clock", "find"}));
  }
}

TEST(SubmitScore, WaitsBeforeInactiveConflict) {
  for (const auto now : {kStart - 1ms, kEnd}) {
    const auto result = run_submit({}, 10, now);
    EXPECT_EQ(result.code, "event_not_active");
    EXPECT_EQ(result.calls, Calls({"lock", "wait", "clock"}));
  }
  EXPECT_EQ(run_submit({}, 10, kEnd - 1ms).code, "");
}

TEST(SubmitScore, ThrowsWhenLockRowIsMissing) {
  const State state{.has_lock_row = false};
  EXPECT_THROW(static_cast<void>(run_submit(state, 1, kStart)),
               std::runtime_error);
}

TEST(ReadMyRank, ReturnsNullsWithoutScore) {
  Calls calls;
  FakeConnection connection(calls, {});
  const auto transaction = connection.begin();
  const MyRank rank = read_my_rank(*transaction, 1, 2);
  EXPECT_FALSE(rank.rank.has_value());
  EXPECT_FALSE(rank.score.has_value());
  EXPECT_EQ(rank.total_participants, 5);
}

TEST(ReadMyRank, ReturnsRankAndScore) {
  Calls calls;
  FakeConnection connection(calls, {.best_score = 70});
  const auto transaction = connection.begin();
  const MyRank rank = read_my_rank(*transaction, 1, 2);
  EXPECT_EQ(rank.rank, 3);
  EXPECT_EQ(rank.score, 70);
  EXPECT_EQ(rank.total_participants, 5);
  EXPECT_EQ(calls, Calls({"rank"}));
}

struct HandlerResult {
  http::Response response;
  Calls calls;
};

// 引数はどちらも文字列だが、テストの中でしか呼ばない
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
server::ExchangePtr make_exchange(const std::string& id,
                                  const std::string& body) {
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  exchange->request.body = body;
  exchange->parameters = {{"event_id", id}};
  return exchange;
}

// 処理を最後まで進める。
HandlerResult run_score_handler(const State& state, const std::string& id,
                                const std::string& body) {
  Calls calls;
  const RecordingClock clock(calls, kStart);
  FakeConnection connection(calls, state);
  const master::Events events = make_events();
  const server::Step first =
      score_handler(events, clock)(make_exchange(id, body));
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
  const server::Step last = offload.work(connection)();
  return {.response = std::get<http::Response>(last.action),
          .calls = std::move(calls)};
}

HandlerResult run_rank_handler(const State& state, const std::string& id) {
  Calls calls;
  const RecordingClock clock(calls, kStart);
  FakeConnection connection(calls, state);
  const master::Events events = make_events();
  const server::Step first =
      my_rank_handler(events, clock)(make_exchange(id, ""));
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kGeneral);
  const server::Step next = offload.work(connection)();
  const auto* wait = std::get_if<server::Wait>(&next.action);
  if (wait != nullptr) {
    const server::Step last = wait->next();
    return {.response = std::get<http::Response>(last.action),
            .calls = std::move(calls)};
  }
  return {.response = std::get<http::Response>(next.action),
          .calls = std::move(calls)};
}

std::string error_code(const http::Response& response) {
  return nlohmann::json::parse(response.body)["error"]["code"];
}

TEST(ScoreHandler, RespondsWithBestScore) {
  const auto result = run_score_handler({}, "1", R"({"score":42})");
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(
      nlohmann::json::parse(result.response.body),
      nlohmann::json({{"event_id", 1}, {"best_score", 42}, {"updated", true}}));
  EXPECT_EQ(result.calls, Calls({"clock", "authenticate", "lock", "clock",
                                 "find", "insert", "commit"}));

  const auto lower =
      run_score_handler({.best_score = 50}, "1", R"({"score":42})");
  EXPECT_EQ(nlohmann::json::parse(lower.response.body),
            nlohmann::json(
                {{"event_id", 1}, {"best_score", 50}, {"updated", false}}));
}

TEST(ScoreHandler, ChecksTokenThenIdThenBodyThenEvent) {
  const auto expired = run_score_handler({.token_expires_at = kStart}, "0", "");
  EXPECT_EQ(expired.response.status, 401);
  EXPECT_EQ(expired.calls, Calls({"clock", "authenticate"}));

  for (const std::string id : {"0", "01", "x", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    const auto invalid = run_score_handler({}, id, R"({"score":1})");
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(error_code(invalid.response), "invalid_parameter");
    EXPECT_EQ(invalid.calls, Calls({"clock", "authenticate"}));
  }
  for (const std::string body :
       {"", "[]", "{}", R"({"score":-1})", R"({"score":1000000000})",
        R"({"score":1.5})", R"({"score":"1"})", R"({"score":null})"}) {
    SCOPED_TRACE(body);
    const auto invalid = run_score_handler({}, "1", body);
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(error_code(invalid.response), "invalid_parameter");
    EXPECT_EQ(invalid.calls, Calls({"clock", "authenticate"}));
  }
}

TEST(ScoreHandler, IgnoresUnknownFields) {
  const auto expected = run_score_handler({}, "1", R"({"score":42})");
  const auto actual = run_score_handler({}, "1", R"({"score":42,"extra":1})");
  EXPECT_EQ(expected.response.status, 200);
  EXPECT_EQ(actual.response.status, expected.response.status);
  EXPECT_EQ(actual.response.body, expected.response.body);
  EXPECT_EQ(actual.calls, expected.calls);
}

TEST(ScoreHandler, AcceptsBoundaryScores) {
  for (const std::string body : {R"({"score":0})", R"({"score":999999999})"}) {
    SCOPED_TRACE(body);
    EXPECT_EQ(run_score_handler({}, "1", body).response.status, 200);
  }
}

TEST(ScoreHandler, ReturnsNotFoundWithoutWaiting) {
  // 2 は種類が raid、3 はマスターにない
  for (const std::string id : {"2", "3"}) {
    SCOPED_TRACE(id);
    const auto result = run_score_handler({}, id, R"({"score":1})");
    EXPECT_EQ(result.response.status, 404);
    EXPECT_EQ(error_code(result.response), "event_not_found");
    EXPECT_EQ(result.calls, Calls({"clock", "authenticate"}));
  }
}

TEST(ScoreHandler, ReturnsConflictOutsidePeriod) {
  Calls calls;
  const RecordingClock clock(calls, kEnd);
  // 期限は終了の時刻より後にし、認証を通す
  FakeConnection connection(calls, {.token_expires_at = kEnd + 1h});
  const master::Events events = make_events();
  const server::Step first =
      score_handler(events, clock)(make_exchange("1", R"({"score":1})"));
  const server::Step last =
      std::get<server::Offload>(first.action).work(connection)();
  const auto& response = std::get<http::Response>(last.action);
  EXPECT_EQ(response.status, 409);
  EXPECT_EQ(error_code(response), "event_not_active");
}

TEST(MyRankHandler, RespondsWithRank) {
  const auto result = run_rank_handler({.best_score = 70}, "1");
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(result.response.body),
            nlohmann::json({{"event_id", 1},
                            {"rank", 3},
                            {"score", 70},
                            {"total_participants", 5}}));
}

TEST(MyRankHandler, RespondsWithNullsWithoutScore) {
  const auto result = run_rank_handler({}, "1");
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(result.response.body),
            nlohmann::json({{"event_id", 1},
                            {"rank", nullptr},
                            {"score", nullptr},
                            {"total_participants", 5}}));
}

TEST(MyRankHandler, ChecksTokenThenIdThenEvent) {
  const auto expired = run_rank_handler({.token_expires_at = kStart}, "0");
  EXPECT_EQ(expired.response.status, 401);
  for (const std::string id : {"0", "x"}) {
    SCOPED_TRACE(id);
    const auto invalid = run_rank_handler({}, id);
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(invalid.calls, Calls({"clock", "authenticate"}));
  }
  for (const std::string id : {"2", "3"}) {
    SCOPED_TRACE(id);
    const auto result = run_rank_handler({}, id);
    EXPECT_EQ(result.response.status, 404);
    EXPECT_EQ(error_code(result.response), "event_not_found");
  }
}

}  // namespace
}  // namespace ghost::ranking
