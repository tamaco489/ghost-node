#include "ghost/login_bonus/receive.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/auth.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/login_bonus/state.hpp"
#include "ghost/present/presents.hpp"
#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/test_support/database.hpp"
#include "ghost/test_support/steps.hpp"

namespace ghost::login_bonus {
namespace {

using namespace std::chrono_literals;
using test_support::backend_pid;
using test_support::connect;
using test_support::run;
using test_support::run_steps;
using test_support::wait_until_blocked;

// 日本時間の 2026-01-03 の 0 時
constexpr sim::Clock::TimePoint kMidnight =
  std::chrono::sys_days{2026y / 1 / 2} + 15h;
constexpr std::int64_t kUser = 9'000'000'000;
constexpr std::int64_t kOther = 1;

nlohmann::json coins(std::int64_t quantity) {
  return {{"type", "coins"}, {"item_id", nullptr}, {"quantity", quantity}};
}

// rewards が空なら、受け取り済みの応答
nlohmann::json body(
  std::int32_t consecutive_days,
  const std::vector<nlohmann::json>& rewards
) {
  return {
    {"received", !rewards.empty()},
    {"consecutive_days", consecutive_days},
    {"rewards", rewards}
  };
}

class LoginBonusDatabaseTest : public ::testing::Test {
 protected:
  // 2 人とも、まだ受け取ったことがない
  void SetUp() override {
    run(*connection_, "TRUNCATE users, login_bonuses, presents");
    for (const std::int64_t id : {kUser, kOther}) {
      run(
        *connection_,
        "INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "VALUES ($1, 'test', 1, $2, $3, $3)",
        {id, kMidnight, kMidnight + std::chrono::days{365}}
      );
      run(
        *connection_,
        "INSERT INTO login_bonuses (user_id, last_date, consecutive_days) "
        "VALUES ($1, NULL, 0)",
        {id}
      );
    }
    clock_.set_fixed(kMidnight);
  }

  void set_state(const State& state) {
    const std::unique_ptr<db::Transaction> transaction = connection_->begin();
    write_state(*transaction, kUser, state);
    transaction->commit();
  }

  State state(std::int64_t user_id = kUser) {
    return read_state(*connection_->begin(), user_id);
  }

  // 新しい順
  std::vector<present::Present> presents(std::int64_t user_id = kUser) {
    return present::read_unreceived(*connection_->begin(), user_id);
  }

  server::Step first_step() {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.headers = {
      {"Authorization", "Bearer user-" + std::to_string(kUser)}
    };
    return receive_handler(rewards_, clock_)(exchange);
  }

  nlohmann::json receive_on(db::Connection& connection) {
    const http::Response response = run_steps(first_step(), connection);
    EXPECT_EQ(response.status, 200) << response.body;
    return nlohmann::json::parse(response.body);
  }
  nlohmann::json receive_now() { return receive_on(*connection_); }

  const sim::SystemClock system_clock_;
  sim::AdjustableClock clock_{system_clock_};
  std::unique_ptr<db::Connection> connection_ = connect();
  const master::LoginBonusRewards rewards_ = make_rewards();

 private:
  // 2 日目だけがアイテムで、ほかは日数の 100 倍のコイン
  master::LoginBonusRewards make_rewards() {
    run(*connection_, "TRUNCATE login_bonus_rewards");
    run(
      *connection_,
      "INSERT INTO login_bonus_rewards (day, reward_type, item_id, quantity) "
      "SELECT day, CASE day WHEN 2 THEN 'item' ELSE 'coins' END, "
      "CASE day WHEN 2 THEN 4001 END, day * 100 "
      "FROM generate_series(1, 7) AS day"
    );
    return master::LoginBonusRewards(*connection_);
  }
};

TEST_F(LoginBonusDatabaseTest, ReceivesOncePerDayInJapan) {
  clock_.set_fixed(kMidnight - 1ms);
  EXPECT_EQ(receive_now(), body(1, {coins(100)}));
  EXPECT_EQ(receive_now(), body(1, {}));
  ASSERT_EQ(presents().size(), 1U);

  clock_.set_fixed(kMidnight);
  const nlohmann::json item = {
    {"type", "item"}, {"item_id", 4001}, {"quantity", 200}
  };
  EXPECT_EQ(receive_now(), body(2, {item}));
  EXPECT_EQ(receive_now(), body(2, {}));

  const std::vector<present::Present> received = presents();
  ASSERT_EQ(received.size(), 2U);
  EXPECT_EQ(
    present::to_json(received.at(0)),
    nlohmann::json(
      {{"reward", item},
       {"message", "ログインボーナス 2 日目"},
       {"created_at", "2026-01-02T15:00:00.000Z"},
       {"expires_at", "2026-02-01T15:00:00.000Z"}}
    )
  );
  EXPECT_EQ(
    present::to_json(received.at(1)),
    nlohmann::json(
      {{"reward", coins(100)},
       {"message", "ログインボーナス 1 日目"},
       {"created_at", "2026-01-02T14:59:59.999Z"},
       {"expires_at", "2026-02-01T14:59:59.999Z"}}
    )
  );
  EXPECT_TRUE(presents(kOther).empty());
  EXPECT_EQ(state(kOther).last_date, std::nullopt);
}

TEST_F(LoginBonusDatabaseTest, RestartsFromOneAfterSkippedDay) {
  EXPECT_EQ(receive_now()["consecutive_days"], 1);
  clock_.set_fixed(kMidnight + 24h);
  EXPECT_EQ(receive_now()["consecutive_days"], 2);
  clock_.set_fixed(kMidnight + 72h);
  EXPECT_EQ(receive_now(), body(1, {coins(100)}));

  // 時刻を前の日に戻しても、もう一度は受け取れない
  clock_.set_fixed(kMidnight + 48h);
  EXPECT_EQ(receive_now(), body(1, {}));
  EXPECT_EQ(presents().size(), 3U);
}

TEST_F(LoginBonusDatabaseTest, RepeatsRewardsEverySevenDays) {
  // 今日は 2026-01-03
  set_state({.last_date = 2026y / 1 / 2, .consecutive_days = 6});
  EXPECT_EQ(receive_now(), body(7, {coins(700)}));
  clock_.set_fixed(kMidnight + 24h);
  EXPECT_EQ(receive_now(), body(8, {coins(100)}));
  EXPECT_EQ(presents().at(0).message, "ログインボーナス 8 日目");
}

TEST_F(LoginBonusDatabaseTest, KeepsDateAsCalendarDate) {
  // 書いた値と読んだ値を同じだけ間違えても分かるように、文字列でも確かめる
  struct Case {
    std::chrono::sys_days date;
    std::string text;
  };
  for (const Case& test :
       {Case{.date = 1969y / 12 / 31, .text = "1969-12-31"},
        Case{.date = 2028y / 2 / 29, .text = "2028-02-29"},
        Case{.date = 9000y / 1 / 1, .text = "9000-01-01"}}) {
    SCOPED_TRACE(test.text);
    set_state({.last_date = test.date, .consecutive_days = 3});
    const State read = state();
    EXPECT_TRUE(read.last_date == test.date);
    EXPECT_EQ(read.consecutive_days, 3);
    EXPECT_EQ(
      connection_->begin()
        ->execute(
          "SELECT to_char(last_date, 'YYYY-MM-DD') "
          "FROM login_bonuses WHERE user_id = $1",
          {kUser}
        )
        .rows.at(0)
        .at(0)
        .get<std::string>(),
      test.text
    );
  }
  set_state({.last_date = std::nullopt, .consecutive_days = 0});
  EXPECT_FALSE(state().last_date.has_value());
}

TEST_F(LoginBonusDatabaseTest, AddsOnePresentWhenSentTogether) {
  constexpr std::size_t kSenders = 5;
  const std::unique_ptr<db::Connection> holder = connect();
  std::unique_ptr<db::Transaction> locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));

  // どれも、まだ受け取っていない状態を読んでから、ロックを待つ
  std::vector<std::unique_ptr<db::Connection>> workers;
  workers.reserve(kSenders);
  std::vector<std::int32_t> pids;
  pids.reserve(kSenders);
  std::vector<std::future<nlohmann::json>> results;
  results.reserve(kSenders);
  for (std::size_t i = 0; i < kSenders; ++i) {
    workers.push_back(connect());
    pids.push_back(backend_pid(*workers.back()->begin()));
    results.push_back(
      std::async(std::launch::async, [this, worker = workers.back().get()] {
        return receive_on(*worker);
      })
    );
  }
  // 待ち始めた接続は、ロックを外すまで待ち続ける。
  // なので、1 本ずつ確かめても、最後には全部が同時に待っている
  for (const std::int32_t pid : pids) {
    ASSERT_TRUE(wait_until_blocked(pid));
  }
  locked->commit();

  int received = 0;
  for (std::future<nlohmann::json>& result : results) {
    const nlohmann::json response = result.get();
    EXPECT_EQ(response["consecutive_days"], 1);
    received += response["received"].get<bool>() ? 1 : 0;
  }
  EXPECT_EQ(received, 1);
  EXPECT_EQ(presents().size(), 1U);
}

TEST_F(LoginBonusDatabaseTest, ReadsDateAfterWaitingForLock) {
  clock_.set_fixed(kMidnight - 1ms);
  const std::unique_ptr<db::Connection> holder = connect();
  std::unique_ptr<db::Transaction> locked = holder->begin();
  ASSERT_TRUE(auth::lock_user(*locked, kUser));
  const std::unique_ptr<db::Connection> worker = connect();
  const std::int32_t pid = backend_pid(*worker->begin());
  std::future<nlohmann::json> received =
    std::async(std::launch::async, [&] { return receive_on(*worker); });
  EXPECT_TRUE(wait_until_blocked(pid));
  clock_.set_fixed(kMidnight);
  locked->commit();
  EXPECT_EQ(received.get(), body(1, {coins(100)}));
  EXPECT_TRUE(state().last_date == std::chrono::sys_days{2026y / 1 / 3});
}

TEST_F(LoginBonusDatabaseTest, FailureKeepsState) {
  run(
    *connection_,
    "CREATE FUNCTION fail_change() RETURNS trigger LANGUAGE plpgsql AS "
    "'BEGIN RAISE EXCEPTION ''test''; END'"
  );
  run(
    *connection_,
    "CREATE TRIGGER fail_change BEFORE INSERT ON presents "
    "FOR EACH ROW EXECUTE FUNCTION fail_change()"
  );
  EXPECT_THROW(receive_now(), std::exception);
  run(*connection_, "DROP TRIGGER fail_change ON presents");
  run(*connection_, "DROP FUNCTION fail_change()");
  EXPECT_EQ(state().last_date, std::nullopt);
  EXPECT_EQ(receive_now(), body(1, {coins(100)}));
}

TEST_F(LoginBonusDatabaseTest, ReturnsUnauthorizedWhenUserDisappears) {
  server::Step step = first_step();
  step = std::get<server::Offload>(step.action).work(*connection_)();
  run(*connection_, "DELETE FROM users WHERE id = $1", {kUser});
  EXPECT_EQ(run_steps(std::move(step), *connection_).status, 401);
}

}  // namespace
}  // namespace ghost::login_bonus
