#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

const std::string kScoreEndpoint = "POST /v1/rankings/{event_id}/scores";
const std::string kTopEndpoint = "GET /v1/rankings/{event_id}";
const std::string kMeEndpoint = "GET /v1/rankings/{event_id}/me";

// 初期のスコアのどれより高い点。初期のスコアは 1000000 以下
constexpr std::int64_t kTopScore = 999'999'999;

constexpr std::int64_t kUser = kRankingUsers.first;

// 開催中、開催前、終了済み、種類が raid のイベント
constexpr const char* kActive = "1";
constexpr const char* kUpcoming = "2";
constexpr const char* kEnded = "3";
constexpr const char* kRaid = "4";

Headers authorization(std::int64_t user_id) {
  return {{"Authorization", "Bearer user-" + std::to_string(user_id)},
          {"Content-Type", "application/json"}};
}

HttpRequest score_request(std::int64_t user_id, std::int64_t score,
                          const std::string& event_id = kActive) {
  return {.method = "POST",
          .path = "/v1/rankings/" + event_id + "/scores",
          .headers = authorization(user_id),
          .body = R"({"score":)" + std::to_string(score) + "}"};
}

HttpRequest me_request(std::int64_t user_id,
                       const std::string& event_id = kActive) {
  return {.method = "GET",
          .path = "/v1/rankings/" + event_id + "/me",
          .headers = authorization(user_id)};
}

HttpRequest top_request(const std::string& query = "",
                        const std::string& event_id = kActive) {
  return {.method = "GET",
          .path = "/v1/rankings/" + event_id + query,
          .headers = authorization(kUser)};
}

class RankingScenario : public ScenarioTest {
 protected:
  // 初期化は 1 万件を超える行を書くので、土台ではなく、ここで行う
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_EQ(reset("rankings"), 204);
  }

  int reset(const std::string& target) {
    return admin_
        .send({.method = "POST",
               .path = "/admin/reset",
               .headers = {{"Content-Type", "application/json"}},
               .body = R"({"targets":[")" + target + R"("]})"})
        .status;
  }

  int put_clock(const std::string& now) {
    return put(admin_, "/admin/clock",
               R"({"mode":"fixed","now":")" + now + R"("})")
        .status;
  }

  int put_latency(const std::string& endpoint, int min_ms, int max_ms) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", endpoint},
                               {"min_ms", min_ms},
                               {"max_ms", max_ms}})
                   .dump())
        .status;
  }

  std::int64_t best_score(std::int64_t user_id) {
    return database_.integer(
        "SELECT best_score FROM ranking_scores WHERE event_id = 1 "
        "AND user_id = " +
        std::to_string(user_id));
  }

  // DB の障害のうち、change に書いた項目だけを変える
  int put_database_fault(const nlohmann::json& change) {
    nlohmann::json body = {{"target", "database"}};
    body.update(change);
    return put(admin_, "/admin/faults", body.dump()).status;
  }

  // 達成した日時が time と一致するか。達成した日時は、応答に出ない
  bool is_achieved_at(std::int64_t user_id, const std::string& time) {
    return database_.integer(
               "SELECT count(*) FROM ranking_scores WHERE event_id = 1 "
               "AND achieved_at = '" +
               time + "' AND user_id = " + std::to_string(user_id)) == 1;
  }

  std::int64_t participants() {
    return database_.integer(
        "SELECT count(*) FROM ranking_scores WHERE event_id = 1");
  }

  // 使うユーザーのスコアを消し、スコアのないところから始める
  void clear_scores(std::int64_t first, std::int64_t last) {
    database_.execute(
        "DELETE FROM ranking_scores WHERE event_id = 1 AND user_id BETWEEN " +
        std::to_string(first) + " AND " + std::to_string(last));
  }

  HttpClient admin_ = admin_client();
  Database database_;
};

TEST_F(RankingScenario, SubmitsScoreAndShowsRankAtOnce) {
  clear_scores(kUser, kUser);
  HttpClient client = load_client();

  const HttpResponse before = client.send(me_request(kUser));
  ASSERT_EQ(before.status, 200) << before.body;
  EXPECT_EQ(before.header("content-type"), "application/json");
  EXPECT_EQ(before.json(),
            nlohmann::json({{"event_id", 1},
                            {"rank", nullptr},
                            {"score", nullptr},
                            {"total_participants", participants()}}));

  const HttpResponse sent = client.send(score_request(kUser, kTopScore));
  ASSERT_EQ(sent.status, 200) << sent.body;
  EXPECT_EQ(sent.json(), nlohmann::json({{"event_id", 1},
                                         {"best_score", kTopScore},
                                         {"updated", true}}));
  EXPECT_EQ(client.send(me_request(kUser)).json(),
            nlohmann::json({{"event_id", 1},
                            {"rank", 1},
                            {"score", kTopScore},
                            {"total_participants", participants()}}));
}

TEST_F(RankingScenario, RegistersZeroAsFirstScore) {
  clear_scores(kUser, kUser);
  HttpClient client = load_client();
  EXPECT_EQ(
      client.send(score_request(kUser, 0)).json(),
      nlohmann::json({{"event_id", 1}, {"best_score", 0}, {"updated", true}}));
  EXPECT_EQ(best_score(kUser), 0);
  EXPECT_EQ(client.send(me_request(kUser)).json()["score"], 0);
}

TEST_F(RankingScenario, KeepsScoreAndTimeUnlessHigher) {
  clear_scores(kUser, kUser);
  HttpClient client = load_client();
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.678Z"), 200);
  ASSERT_EQ(client.send(score_request(kUser, 500)).status, 200);
  EXPECT_TRUE(is_achieved_at(kUser, "2030-01-02T03:04:05.678Z"));
  ASSERT_EQ(put_clock("2030-01-02T03:04:09.000Z"), 200);
  for (const std::int64_t score : {500, 400, 0}) {
    SCOPED_TRACE(score);
    const HttpResponse response = client.send(score_request(kUser, score));
    ASSERT_EQ(response.status, 200) << response.body;
    EXPECT_EQ(response.json(),
              nlohmann::json(
                  {{"event_id", 1}, {"best_score", 500}, {"updated", false}}));
    EXPECT_EQ(best_score(kUser), 500);
    EXPECT_TRUE(is_achieved_at(kUser, "2030-01-02T03:04:05.678Z"));
  }
  EXPECT_EQ(client.send(score_request(kUser, 501)).json()["updated"], true);
  EXPECT_TRUE(is_achieved_at(kUser, "2030-01-02T03:04:09.000Z"));
}

TEST_F(RankingScenario, RanksEarlierAchievementFirstThenSmallerUserId) {
  const std::int64_t first = kRankingUsers.first;
  const std::int64_t last = kRankingUsers.first + 3;
  clear_scores(first, last);
  HttpClient client = load_client();

  ASSERT_EQ(put_clock("2030-01-02T03:04:05.000Z"), 200);
  ASSERT_EQ(client.send(score_request(first + 2, kTopScore)).status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:04:06.000Z"), 200);
  ASSERT_EQ(client.send(score_request(first, kTopScore)).status, 200);
  // 時刻を固定したままの同点は、user_id の順になる
  ASSERT_EQ(client.send(score_request(first + 3, kTopScore)).status, 200);
  ASSERT_EQ(client.send(score_request(first + 1, kTopScore)).status, 200);

  // 先に達成した first + 2、次に同じ時刻の first、first + 1、first + 3
  for (const auto& [user_id, rank] :
       {std::pair{first + 2, 1}, std::pair{first, 2}, std::pair{first + 1, 3},
        std::pair{first + 3, 4}}) {
    SCOPED_TRACE(user_id);
    EXPECT_EQ(client.send(me_request(user_id)).json()["rank"], rank);
  }
}

TEST_F(RankingScenario, RejectsInvalidRequests) {
  HttpClient client = load_client();
  HttpRequest without_token = score_request(kUser, 1);
  without_token.headers.erase(std::string("Authorization"));
  const HttpResponse unauthorized = client.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  HttpRequest me_without_token = me_request(kUser);
  me_without_token.headers.erase(std::string("Authorization"));
  EXPECT_TRUE(is_error(client.send(me_without_token), 401, "unauthorized"));

  for (const std::string id : {"0", "-1", "01", "x"}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, id)), 400,
                         "invalid_parameter"));
    EXPECT_TRUE(
        is_error(client.send(me_request(kUser, id)), 400, "invalid_parameter"));
  }
  for (const std::string body :
       {"", "[]", "{}", R"({"score":-1})", R"({"score":1000000000})",
        R"({"score":1.5})", R"({"score":"1"})", R"({"score":null})"}) {
    SCOPED_TRACE(body);
    HttpRequest request = score_request(kUser, 1);
    request.body = body;
    EXPECT_TRUE(is_error(client.send(request), 400, "invalid_parameter"));
  }
  // 種類が ranking でないイベントと、ないイベント
  for (const std::string id : {kRaid, "99999"}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, id)), 404,
                         "event_not_found"));
    EXPECT_TRUE(
        is_error(client.send(me_request(kUser, id)), 404, "event_not_found"));
  }
  // 開催の前と後
  for (const std::string id : {kUpcoming, kEnded}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, id)), 409,
                         "event_not_active"));
  }
}

TEST_F(RankingScenario, IgnoresUnknownFields) {
  clear_scores(kUser, kUser);
  HttpRequest request = score_request(kUser, 1);
  request.body = R"({"score":1,"extra":1})";
  const HttpResponse sent = load_client().send(request);
  ASSERT_EQ(sent.status, 200) << sent.body;
  EXPECT_EQ(
      sent.json(),
      nlohmann::json({{"event_id", 1}, {"best_score", 1}, {"updated", true}}));
}

// 期間は db/master/events.csv の値。kUpcoming は 2099 年に始まり、kEnded は
// 2000 年に終わる。
TEST_F(RankingScenario, AcceptsScoreOnlyFromStartUntilEnd) {
  HttpClient client = load_client();
  ASSERT_EQ(put_clock("2098-12-31T23:59:59Z"), 200);
  EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, kUpcoming)), 409,
                       "event_not_active"));
  ASSERT_EQ(put_clock("2099-01-01T00:00:00Z"), 200);
  EXPECT_EQ(client.send(score_request(kUser, 1, kUpcoming)).status, 200);

  ASSERT_EQ(put_clock("2000-12-31T23:59:58Z"), 200);
  EXPECT_EQ(client.send(score_request(kUser, 1, kEnded)).status, 200);
  ASSERT_EQ(put_clock("2000-12-31T23:59:59Z"), 200);
  EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, kEnded)), 409,
                       "event_not_active"));
}

TEST_F(RankingScenario, LimitsDelay) {
  EXPECT_EQ(put_latency(kScoreEndpoint, 0, 201), 400);
  EXPECT_EQ(put_latency(kScoreEndpoint, 0, 200), 200);
}

TEST_F(RankingScenario, WaitsByDefault) {
  ASSERT_EQ(reset("latency"), 204);
  auto start = SteadyClock::now();
  EXPECT_EQ(load_client().send(score_request(kUser, 1)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 3ms);
  start = SteadyClock::now();
  EXPECT_EQ(load_client().send(me_request(kUser)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 20ms);
}

TEST_F(RankingScenario, WaitsInLockEvenWhenConflict) {
  ASSERT_EQ(put_latency(kScoreEndpoint, 100, 100), 200);
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  const auto start = SteadyClock::now();
  std::vector<HttpRequest> requests;
  requests.reserve(3);
  for (std::int64_t i = 0; i < 3; ++i) {
    requests.push_back(score_request(kUser + i, 1, kUpcoming));
  }
  EXPECT_EQ(count_outcomes(send_together(requests)),
            OutcomeCounts({{"409 event_not_active", 3}}));
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(RankingScenario, DoesNotWaitForInvalidRequests) {
  ASSERT_EQ(put_latency(kScoreEndpoint, 200, 200), 200);
  const auto start = SteadyClock::now();
  HttpClient client = load_client();
  EXPECT_EQ(client.send(score_request(kUser, 1, kRaid)).status, 404);
  EXPECT_EQ(client.send(score_request(kUser, -1)).status, 400);
  EXPECT_EQ(client.send(score_request(kUser, 1, "0")).status, 400);
  EXPECT_LT(SteadyClock::now() - start, 200ms);
}

TEST_F(RankingScenario, MissingEventDoesNotUseDatabaseFault) {
  ASSERT_EQ(put_database_fault({{"latency_ms", {{"min", 3000}, {"max", 3000}}},
                                {"fail_next", 2}}),
            200);
  const auto start = SteadyClock::now();
  HttpClient client = load_client();
  EXPECT_EQ(client.send(score_request(kUser, -1, kRaid)).status, 400);
  EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, kRaid)), 404,
                       "event_not_found"));
  EXPECT_TRUE(
      is_error(client.send(me_request(kUser, kRaid)), 404, "event_not_found"));
  EXPECT_LT(SteadyClock::now() - start, 3000ms);
  EXPECT_EQ(put(admin_, "/admin/faults", R"({"target":"database"})")
                .json()["fail_next"],
            2);

  // イベントがあれば、どちらも障害を引く
  ASSERT_EQ(put_database_fault({{"latency_ms", {{"min", 0}, {"max", 0}}}}),
            200);
  EXPECT_TRUE(
      is_error(client.send(score_request(kUser, 1)), 500, "internal_error"));
  EXPECT_TRUE(is_error(client.send(me_request(kUser)), 500, "internal_error"));
  EXPECT_EQ(client.send(me_request(kUser)).status, 200);
}

TEST_F(RankingScenario, KeepsHighestScoreOfSameUserSentConcurrently) {
  const std::int64_t user_id = kConcurrentUsers.first;
  ASSERT_EQ(put_latency(kScoreEndpoint, 1, 2), 200);
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    clear_scores(user_id, user_id);
    std::vector<HttpRequest> requests;
    requests.reserve(20);
    for (std::int64_t i = 0; i < 20; ++i) {
      // 送る順と、点の順を変える
      requests.push_back(score_request(user_id, kTopScore - (i * 7) % 20));
    }
    EXPECT_EQ(count_outcomes(send_together(requests)),
              OutcomeCounts({{"200", 20}}));
    EXPECT_EQ(best_score(user_id), kTopScore);
    EXPECT_EQ(load_client().send(me_request(user_id)).json()["rank"], 1);
  }
}

TEST_F(RankingScenario, ListsTopInRankOrder) {
  HttpClient client = load_client();
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.678Z"), 200);
  ASSERT_EQ(client.send(score_request(kUser + 1, kTopScore)).status, 200);
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  const HttpResponse response = client.send(top_request("?limit=3"));
  ASSERT_EQ(response.status, 200) << response.body;
  EXPECT_EQ(response.header("content-type"), "application/json");
  const nlohmann::json body = response.json();
  EXPECT_EQ(body["event_id"], 1);
  EXPECT_EQ(body["aggregated_at"], "2030-01-02T03:04:05.678Z");
  ASSERT_EQ(body["entries"].size(), 3U);
  EXPECT_EQ(body["entries"].at(0)["user_id"], kUser);
  EXPECT_EQ(body["entries"].at(1)["user_id"], kUser + 1);
  EXPECT_EQ(body["entries"].at(1)["score"], kTopScore);
  for (std::size_t i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    const nlohmann::json& entry = body["entries"].at(i);
    EXPECT_EQ(entry["rank"], i + 1);
    EXPECT_EQ(database_.integer(
                  "SELECT count(*) FROM users WHERE id = " +
                  std::to_string(entry["user_id"].get<std::int64_t>()) +
                  " AND name = '" + entry["name"].get<std::string>() + "'"),
              1);
  }
  EXPECT_EQ(client.send(top_request()).json()["entries"].size(), 100U);
}

TEST_F(RankingScenario, ReflectsScoreInTopAfter30Seconds) {
  HttpClient client = load_client();
  ASSERT_EQ(put_clock("2030-01-02T03:04:00.000Z"), 200);
  const std::string before = client.send(top_request()).body;
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:04:29.999Z"), 200);
  EXPECT_EQ(client.send(top_request()).body, before);
  ASSERT_EQ(put_clock("2030-01-02T03:04:30.000Z"), 200);
  const nlohmann::json after = client.send(top_request()).json();
  EXPECT_EQ(after["aggregated_at"], "2030-01-02T03:04:30.000Z");
  EXPECT_EQ(after["entries"].at(0)["user_id"], kUser);
}

TEST_F(RankingScenario, AggregatesAgainWhenClockReturnsToRealTime) {
  HttpClient client = load_client();
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.000Z"), 200);
  ASSERT_EQ(client.send(top_request()).status, 200);
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_EQ(reset("clock"), 204);
  const nlohmann::json after = client.send(top_request()).json();
  EXPECT_NE(after["aggregated_at"], "2030-01-02T03:04:05.000Z");
  EXPECT_EQ(after["entries"].at(0)["user_id"], kUser);
}

TEST_F(RankingScenario, ResetRestoresTopAtOnce) {
  HttpClient client = load_client();
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.000Z"), 200);
  const std::string initial = client.send(top_request()).body;
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:05:05.000Z"), 200);
  ASSERT_EQ(client.send(top_request()).json()["entries"].at(0)["user_id"],
            kUser);
  ASSERT_EQ(put_clock("2030-01-02T03:04:05.000Z"), 200);
  ASSERT_EQ(reset("rankings"), 204);
  EXPECT_EQ(client.send(top_request()).body, initial);
  // 時刻を変えずに初期化しても、キャッシュが残らない
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  EXPECT_EQ(client.send(top_request()).body, initial);
  ASSERT_EQ(reset("rankings"), 204);
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  EXPECT_EQ(client.send(top_request()).json()["entries"].at(0)["user_id"],
            kUser);
}

// 集計する 1 件だけが DB の障害を引くので、500 の数が、集計した件数になる
TEST_F(RankingScenario, OnlyOneAggregatesWhenCacheExpires) {
  ASSERT_EQ(put_clock("2030-01-02T03:04:00.000Z"), 200);
  ASSERT_EQ(load_client().send(top_request()).status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:04:30.000Z"), 200);
  // 失敗した 1 件のあとに集計し直さないように、全員が届くまで失敗を遅らせる
  ASSERT_EQ(put_database_fault({{"latency_ms", {{"min", 3000}, {"max", 3000}}},
                                {"error_rate", 1}}),
            200);
  EXPECT_EQ(count_outcomes(send_together(std::vector(40, top_request()))),
            OutcomeCounts({{"200", 39}, {"500 internal_error", 1}}));
}

// 待つ件数を一般用のワーカーの 16 本より多くし、ワーカーを持たないことも
// 確かめる
TEST_F(RankingScenario, WaitersContinueAfterOneAggregationFails) {
  ASSERT_EQ(put_database_fault({{"latency_ms", {{"min", 300}, {"max", 300}}},
                                {"fail_next", 1}}),
            200);
  EXPECT_EQ(count_outcomes(send_together(std::vector(40, top_request()))),
            OutcomeCounts({{"200", 39}, {"500 internal_error", 1}}));
}

TEST_F(RankingScenario, CachedTopIgnoresDatabaseFault) {
  HttpClient client = load_client();
  ASSERT_EQ(put_clock("2030-01-02T03:04:00.000Z"), 200);
  ASSERT_EQ(client.send(top_request()).status, 200);
  ASSERT_EQ(put_database_fault({{"fail_next", 1}}), 200);
  EXPECT_EQ(client.send(top_request()).status, 200);
  ASSERT_EQ(put_clock("2030-01-02T03:04:30.000Z"), 200);
  EXPECT_TRUE(is_error(client.send(top_request()), 500, "internal_error"));
  EXPECT_EQ(client.send(top_request()).status, 200);
}

TEST_F(RankingScenario, WaitsForTopAggregationByDefault) {
  ASSERT_EQ(reset("latency"), 204);
  HttpClient client = load_client();
  const auto start = SteadyClock::now();
  EXPECT_EQ(client.send(top_request()).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(RankingScenario, RejectsInvalidTopRequests) {
  HttpClient client = load_client();
  HttpRequest without_token = top_request("?limit=0", "0");
  without_token.headers.erase(std::string("Authorization"));
  EXPECT_TRUE(is_error(client.send(without_token), 401, "unauthorized"));
  for (const std::string query :
       {"?limit=0", "?limit=101", "?limit=x", "?limit=", "?limit=1&limit=1"}) {
    SCOPED_TRACE(query);
    EXPECT_TRUE(is_error(client.send(top_request(query, kRaid)), 400,
                         "invalid_parameter"));
  }
  for (const std::string id : {"0", "-1", "01", "x"}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(
        is_error(client.send(top_request("", id)), 400, "invalid_parameter"));
  }
  for (const std::string id : {kRaid, "99999"}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(
        is_error(client.send(top_request("", id)), 404, "event_not_found"));
  }
}

TEST_F(RankingScenario, RestoresInitialRanking) {
  clear_scores(kUser, kUser);
  ASSERT_EQ(load_client().send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_EQ(reset("rankings"), 204);
  EXPECT_EQ(database_.integer("SELECT count(*) FROM ranking_scores"),
            database_.integer("SELECT count(*) FROM ranking_initial_scores"));
  EXPECT_EQ(database_.integer(
                "SELECT count(*) FROM (SELECT event_id, user_id, best_score, "
                "achieved_at FROM ranking_scores EXCEPT SELECT event_id, "
                "user_id, best_score, achieved_at FROM ranking_initial_scores) "
                "AS diff"),
            0);
}

}  // namespace
}  // namespace ghost::scenario
