#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <latch>
#include <map>
#include <nlohmann/json.hpp>
#include <numeric>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

const std::string kJoinEndpoint = "POST /v1/guilds/{guild_id}/join";

constexpr std::int64_t kUser = kGuildUsers.first;
constexpr std::int64_t kOtherUser = kGuildUsers.first + 1;

HttpRequest request(std::string method, std::int64_t user_id,
                    const std::string& path) {
  return {
      .method = std::move(method),
      .path = path,
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}}};
}

HttpRequest join_request(std::int64_t user_id, const std::string& guild = "1") {
  return request("POST", user_id, "/v1/guilds/" + guild + "/join");
}

HttpRequest state_request(std::int64_t user_id,
                          const std::string& guild = "1") {
  return request("GET", user_id, "/v1/guilds/" + guild);
}

// 結果 (200、または 409 の code) ごとの件数。
using Counts = std::map<std::string, int>;

std::string outcome_of(const HttpResponse& response) {
  std::string status = std::to_string(response.status);
  if (response.status == 200) {
    return status;
  }
  return status + " " +
         response.json().at("error").at("code").get<std::string>();
}

// users のそれぞれが、別の接続で、ギルドに同時に加入する。guilds は、users と
// 同じ長さで、加入先を指す。
std::vector<std::string> join_concurrently(
    const std::vector<std::int64_t>& users,
    const std::vector<std::string>& guilds) {
  std::vector<std::string> outcomes(users.size());
  std::latch ready(static_cast<std::ptrdiff_t>(users.size()));
  {
    std::vector<std::jthread> threads;
    threads.reserve(users.size());
    for (std::size_t i = 0; i < users.size(); ++i) {
      threads.emplace_back([&, i] {
        ready.arrive_and_wait();
        try {
          outcomes.at(i) =
              outcome_of(load_client().send(join_request(users[i], guilds[i])));
        } catch (const std::exception& error) {
          outcomes.at(i) = error.what();
        }
      });
    }
  }
  return outcomes;
}

Counts count(const std::vector<std::string>& outcomes) {
  Counts counts;
  for (const std::string& outcome : outcomes) {
    ++counts[outcome];
  }
  return counts;
}

class GuildScenario : public ScenarioTest {
 protected:
  // 初期化は定員を戻さないので、テストが変えた定員を、マスターの値に戻す
  void SetUp() override {
    ScenarioTest::SetUp();
    if (HasFatalFailure()) {
      return;
    }
    database_.execute(
        "UPDATE guilds SET capacity = 30 WHERE id BETWEEN 1 AND 5");
  }

  int put_latency(int min_ms, int max_ms) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", kJoinEndpoint},
                               {"min_ms", min_ms},
                               {"max_ms", max_ms}})
                   .dump())
        .status;
  }

  std::int64_t member_rows(int guild) {
    return database_.integer(
        "SELECT count(*) FROM guild_members WHERE guild_id = " +
        std::to_string(guild));
  }

  std::int64_t member_count(int guild) {
    return database_.integer("SELECT member_count FROM guilds WHERE id = " +
                             std::to_string(guild));
  }

  HttpClient admin_ = admin_client();
  Database database_;
};

TEST_F(GuildScenario, ReadsStateOfEmptyGuild) {
  HttpClient client = load_client();
  const HttpResponse state = client.send(state_request(kUser));
  ASSERT_EQ(state.status, 200) << state.body;
  EXPECT_EQ(state.header("content-type"), "application/json");
  EXPECT_EQ(state.json(), nlohmann::json({{"id", 1},
                                          {"name", "はじまりの騎士団"},
                                          {"capacity", 30},
                                          {"member_count", 0},
                                          {"members", nlohmann::json::array()},
                                          {"shared_coins", 150000}}));
}

TEST_F(GuildScenario, JoinsAndListsMember) {
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-02T03:04:05.678Z"})")
                .status,
            200);
  HttpClient client = load_client();
  const HttpResponse joined = client.send(join_request(kUser));
  ASSERT_EQ(joined.status, 200) << joined.body;
  EXPECT_EQ(joined.header("content-type"), "application/json");
  EXPECT_EQ(joined.json(),
            nlohmann::json({{"guild_id", 1},
                            {"member_count", 1},
                            {"capacity", 30},
                            {"joined_at", "2030-01-02T03:04:05.678Z"}}));

  const nlohmann::json state = client.send(state_request(kOtherUser)).json();
  EXPECT_EQ(state["member_count"], 1);
  ASSERT_EQ(state["members"].size(), 1U);
  EXPECT_EQ(state["members"][0]["user_id"], kUser);
  EXPECT_FALSE(state["members"][0]["name"].get<std::string>().empty());
  EXPECT_EQ(state["members"][0]["joined_at"], "2030-01-02T03:04:05.678Z");
  EXPECT_EQ(member_rows(1), 1);
  EXPECT_EQ(member_count(1), 1);
}

TEST_F(GuildScenario, RejectsInvalidRequest) {
  HttpClient client = load_client();
  for (const bool join : {false, true}) {
    SCOPED_TRACE(join);
    const auto make = [join](std::int64_t user_id, const std::string& guild) {
      return join ? join_request(user_id, guild)
                  : state_request(user_id, guild);
    };
    HttpRequest without_token = make(kUser, "0");
    without_token.headers.clear();
    const HttpResponse unauthorized = client.send(without_token);
    EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
    EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
    EXPECT_TRUE(
        is_error(client.send(make(kUser, "0")), 400, "invalid_parameter"));
    EXPECT_TRUE(
        is_error(client.send(make(kUser, "x")), 400, "invalid_parameter"));
    const HttpResponse missing = client.send(make(kUser, "99999"));
    EXPECT_TRUE(is_error(missing, 404, "guild_not_found"));
    EXPECT_EQ(missing.json()["error"]["message"], "guild 99999 was not found");
  }
  EXPECT_EQ(member_rows(1), 0);
}

TEST_F(GuildScenario, RejectsSecondJoinAndFullGuild) {
  HttpClient client = load_client();
  ASSERT_EQ(client.send(join_request(kUser)).status, 200);
  EXPECT_TRUE(
      is_error(client.send(join_request(kUser)), 409, "already_in_guild"));
  EXPECT_TRUE(
      is_error(client.send(join_request(kUser, "2")), 409, "already_in_guild"));
  EXPECT_EQ(member_rows(1), 1);
  EXPECT_EQ(member_rows(2), 0);

  database_.execute("UPDATE guilds SET capacity = 1 WHERE id = 2");
  ASSERT_EQ(client.send(join_request(kOtherUser, "2")).status, 200);
  const HttpResponse full =
      client.send(join_request(kGuildUsers.first + 2, "2"));
  EXPECT_TRUE(is_error(full, 409, "guild_full"));
  EXPECT_EQ(member_count(2), 1);
}

TEST_F(GuildScenario, LimitsDelay) {
  EXPECT_EQ(put_latency(0, 201), 400);
  EXPECT_EQ(put_latency(0, 200), 200);
}

TEST_F(GuildScenario, WaitsByDefaultOnlyWhenJoining) {
  ASSERT_EQ(admin_.send({.method = "POST", .path = "/admin/reset"}).status,
            204);
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_client().send(join_request(kUser)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 10ms);
}

TEST_F(GuildScenario, WaitsInLockEvenWhenFull) {
  ASSERT_EQ(put_latency(100, 100), 200);
  database_.execute("UPDATE guilds SET capacity = 1 WHERE id = 1");
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  const auto start = SteadyClock::now();
  const std::vector<std::int64_t> users = {kUser, kOtherUser,
                                           kGuildUsers.first + 2};
  EXPECT_EQ(count(join_concurrently(users, {"1", "1", "1"})),
            Counts({{"200", 1}, {"409 guild_full", 2}}));
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(GuildScenario, FillsGuildWhenJoinedConcurrently) {
  ASSERT_EQ(put_latency(1, 2), 200);
  std::vector<std::int64_t> users(100);
  std::iota(users.begin(), users.end(), kConcurrentUsers.first);
  const std::vector<std::string> guilds(users.size(), "1");
  EXPECT_EQ(count(join_concurrently(users, guilds)),
            Counts({{"200", 30}, {"409 guild_full", 70}}));
  EXPECT_EQ(member_count(1), 30);
  EXPECT_EQ(member_rows(1), 30);
  EXPECT_EQ(load_client().send(state_request(kUser)).json()["members"].size(),
            30U);
}

TEST_F(GuildScenario, JoinsOnlyOneGuildWhenSameUserJoinsTwoConcurrently) {
  ASSERT_EQ(put_latency(1, 2), 200);
  constexpr std::int64_t kUsers = 50;
  // 定員が加入する人数より小さいと、先に埋まったギルドへの加入が guild_full
  // になり、already_in_guild を確かめられない
  database_.execute("UPDATE guilds SET capacity = " +
                    std::to_string(kUsers + 1) + " WHERE id IN (1, 2)");
  std::vector<std::int64_t> users;
  std::vector<std::string> guilds;
  for (std::int64_t i = 0; i < kUsers; ++i) {
    users.insert(users.end(), 2, kConcurrentUsers.first + i);
    guilds.emplace_back("1");
    guilds.emplace_back("2");
  }
  const auto outcomes = join_concurrently(users, guilds);
  for (std::size_t i = 0; i < outcomes.size(); i += 2) {
    SCOPED_TRACE(users.at(i));
    EXPECT_EQ(std::multiset<std::string>({outcomes.at(i), outcomes.at(i + 1)}),
              std::multiset<std::string>({"200", "409 already_in_guild"}));
  }
  EXPECT_EQ(member_rows(1) + member_rows(2), kUsers);
  EXPECT_EQ(member_count(1), member_rows(1));
  EXPECT_EQ(member_count(2), member_rows(2));
}

TEST_F(GuildScenario, ResetAllowsJoiningAgain) {
  HttpClient client = load_client();
  ASSERT_EQ(client.send(join_request(kUser)).status, 200);
  database_.execute("UPDATE guilds SET shared_coins = 1 WHERE id = 1");
  EXPECT_TRUE(
      is_error(client.send(join_request(kUser)), 409, "already_in_guild"));

  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["guilds"]})"})
                .status,
            204);
  EXPECT_EQ(member_rows(1), 0);
  EXPECT_EQ(member_count(1), 0);
  EXPECT_EQ(client.send(state_request(kUser)).json()["shared_coins"], 150000);
  EXPECT_EQ(client.send(join_request(kUser)).status, 200);
}

// 時間ではなく順番で確かめる。加入がギルドの行のロックを待つ間に、状態の読み出し
// と、ほかの処理が終わるか
TEST_F(GuildScenario, DoesNotBlockStateAndOtherEndpoints) {
  Database holder;
  holder.execute("BEGIN");
  holder.execute("SELECT 1 FROM guilds WHERE id = 1 FOR UPDATE");
  std::atomic<bool> done = false;
  std::string outcome;
  std::jthread joining([&] {
    try {
      outcome = outcome_of(load_client().send(join_request(kUser)));
    } catch (const std::exception& error) {
      outcome = error.what();
    }
    done = true;
  });
  const auto deadline = SteadyClock::now() + 20s;
  while (database_.integer("SELECT count(*) FROM pg_stat_activity "
                           "WHERE wait_event_type = 'Lock'") < 1 &&
         SteadyClock::now() < deadline) {
    std::this_thread::sleep_for(1ms);
  }
  // 状態の読み出しは、ロックを待たない
  HttpClient load = load_client();
  EXPECT_EQ(load.send(state_request(kOtherUser)).status, 200);
  EXPECT_EQ(load.send(request("GET", kOtherUser, "/v1/users/me")).status, 200);
  EXPECT_FALSE(done);

  holder.execute("ROLLBACK");
  joining.join();
  EXPECT_EQ(outcome, "200");
  EXPECT_EQ(member_rows(1), 1);
}

}  // namespace
}  // namespace ghost::scenario
