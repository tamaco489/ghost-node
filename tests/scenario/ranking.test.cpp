#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/request.hpp"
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

HttpRequest score_request(std::int64_t user_id, std::int64_t score,
                          const std::string& event_id = kActive) {
  return authorized_json_request(user_id, "POST",
                                 "/v1/rankings/" + event_id + "/scores",
                                 R"({"score":)" + std::to_string(score) + "}");
}

HttpRequest me_request(std::int64_t user_id,
                       const std::string& event_id = kActive) {
  return authorized_request(user_id, "GET", "/v1/rankings/" + event_id + "/me");
}

HttpRequest top_request(const std::string& query = "",
                        const std::string& event_id = kActive) {
  return authorized_request(kUser, "GET", "/v1/rankings/" + event_id + query);
}

class Ranking : public ScenarioTest {
 protected:
  // 初期化は 1 万件を超える行を書くので、土台ではなく、ここで行う
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(reset_state({"rankings"}));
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

  Database database_;
};

TEST_F(Ranking, SubmitsScoreAndShowsRankAtOnce) {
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

TEST_F(Ranking, KeepsScoreAndTimeUnlessHigher) {
  clear_scores(kUser, kUser);
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  ASSERT_EQ(client.send(score_request(kUser, 500)).status, 200);
  EXPECT_TRUE(is_achieved_at(kUser, "2030-01-02T03:04:05.678Z"));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:09.000Z"));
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

TEST_F(Ranking, RejectsInvalidRequests) {
  HttpClient client = load_client();
  const HttpRequest anonymous = without_token(score_request(kUser, 1));
  const HttpResponse unauthorized = client.send(anonymous);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  const HttpRequest me_without_token = without_token(me_request(kUser));
  EXPECT_TRUE(is_error(client.send(me_without_token), 401, "unauthorized"));

  EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, "0")), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(
      is_error(client.send(me_request(kUser, "0")), 400, "invalid_parameter"));
  HttpRequest too_large = score_request(kUser, 1);
  too_large.body = R"({"score":1000000000})";
  EXPECT_TRUE(is_error(client.send(too_large), 400, "invalid_parameter"));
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

// 期間は db/master/events.csv の値。kUpcoming は 2099 年に始まる。
TEST_F(Ranking, AcceptsScoreOnlyFromStart) {
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2098-12-31T23:59:59Z"));
  EXPECT_TRUE(is_error(client.send(score_request(kUser, 1, kUpcoming)), 409,
                       "event_not_active"));
  ASSERT_NO_FATAL_FAILURE(set_clock("2099-01-01T00:00:00Z"));
  EXPECT_EQ(client.send(score_request(kUser, 1, kUpcoming)).status, 200);
}

TEST_F(Ranking, WaitsByDefault) {
  ASSERT_NO_FATAL_FAILURE(reset_state({"latency"}));
  auto start = SteadyClock::now();
  EXPECT_EQ(load_client().send(score_request(kUser, 1)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 3ms);
  start = SteadyClock::now();
  EXPECT_EQ(load_client().send(me_request(kUser)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 20ms);
}

TEST_F(Ranking, WaitsInLockEvenWhenConflict) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kScoreEndpoint, 100ms, 100ms));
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

TEST_F(Ranking, DoesNotWaitForInvalidRequests) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kScoreEndpoint, 200ms, 200ms));
  HttpClient client = load_client();
  // 遅延は上限の 200 ミリ秒までなので、合計ではなく 1 件ずつ測る
  const auto expect_at_once = [&client](const HttpRequest& request,
                                        int status) {
    SCOPED_TRACE(status);
    const auto start = SteadyClock::now();
    EXPECT_EQ(client.send(request).status, status);
    EXPECT_LT(SteadyClock::now() - start, 200ms);
  };
  expect_at_once(score_request(kUser, 1, kRaid), 404);
  expect_at_once(score_request(kUser, -1), 400);
  expect_at_once(score_request(kUser, 1, "0"), 400);
}

TEST_F(Ranking, MissingEventDoesNotUseDatabaseFault) {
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

TEST_F(Ranking, KeepsHighestScoreOfSameUserSentConcurrently) {
  const std::int64_t user_id = kConcurrentUsers.first;
  ASSERT_NO_FATAL_FAILURE(set_latency(kScoreEndpoint, 1ms, 2ms));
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

TEST_F(Ranking, ListsTopInRankOrder) {
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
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

TEST_F(Ranking, ReflectsScoreInTopAfter30Seconds) {
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:00.000Z"));
  const std::string before = client.send(top_request()).body;
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:29.999Z"));
  EXPECT_EQ(client.send(top_request()).body, before);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:30.000Z"));
  const nlohmann::json after = client.send(top_request()).json();
  EXPECT_EQ(after["aggregated_at"], "2030-01-02T03:04:30.000Z");
  EXPECT_EQ(after["entries"].at(0)["user_id"], kUser);
}

TEST_F(Ranking, AggregatesAgainWhenClockReturnsToRealTime) {
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.000Z"));
  ASSERT_EQ(client.send(top_request()).status, 200);
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_NO_FATAL_FAILURE(reset_state({"clock"}));
  const nlohmann::json after = client.send(top_request()).json();
  EXPECT_NE(after["aggregated_at"], "2030-01-02T03:04:05.000Z");
  EXPECT_EQ(after["entries"].at(0)["user_id"], kUser);
}

TEST_F(Ranking, ResetRestoresTopAtOnce) {
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.000Z"));
  const std::string initial = client.send(top_request()).body;
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:05:05.000Z"));
  ASSERT_EQ(client.send(top_request()).json()["entries"].at(0)["user_id"],
            kUser);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.000Z"));
  ASSERT_NO_FATAL_FAILURE(reset_state({"rankings"}));
  EXPECT_EQ(client.send(top_request()).body, initial);
  // 時刻を変えずに初期化しても、キャッシュが残らない
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  EXPECT_EQ(client.send(top_request()).body, initial);
  ASSERT_NO_FATAL_FAILURE(reset_state({"rankings"}));
  ASSERT_EQ(client.send(score_request(kUser, kTopScore)).status, 200);
  EXPECT_EQ(client.send(top_request()).json()["entries"].at(0)["user_id"],
            kUser);
}

// 集計する 1 件だけが DB の障害を引くので、500 の数が、集計した件数になる
TEST_F(Ranking, OnlyOneAggregatesWhenCacheExpires) {
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:00.000Z"));
  ASSERT_EQ(load_client().send(top_request()).status, 200);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:30.000Z"));
  // 失敗した 1 件のあとに集計し直さないように、全員が届くまで失敗を遅らせる
  ASSERT_EQ(put_database_fault({{"latency_ms", {{"min", 3000}, {"max", 3000}}},
                                {"error_rate", 1}}),
            200);
  EXPECT_EQ(count_outcomes(send_together(std::vector(40, top_request()))),
            OutcomeCounts({{"200", 39}, {"500 internal_error", 1}}));
}

// 待つ件数を一般用のワーカーの 16 本より多くする。
// ワーカーを持たないことも確かめる
TEST_F(Ranking, WaitersContinueAfterOneAggregationFails) {
  ASSERT_EQ(put_database_fault({{"latency_ms", {{"min", 300}, {"max", 300}}},
                                {"fail_next", 1}}),
            200);
  EXPECT_EQ(count_outcomes(send_together(std::vector(40, top_request()))),
            OutcomeCounts({{"200", 39}, {"500 internal_error", 1}}));
}

TEST_F(Ranking, CachedTopIgnoresDatabaseFault) {
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:00.000Z"));
  ASSERT_EQ(client.send(top_request()).status, 200);
  ASSERT_NO_FATAL_FAILURE(fail_next_database());
  EXPECT_EQ(client.send(top_request()).status, 200);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:30.000Z"));
  EXPECT_TRUE(is_error(client.send(top_request()), 500, "internal_error"));
  EXPECT_EQ(client.send(top_request()).status, 200);
}

TEST_F(Ranking, WaitsByDefaultForTopAggregation) {
  ASSERT_NO_FATAL_FAILURE(reset_state({"latency"}));
  HttpClient client = load_client();
  const auto start = SteadyClock::now();
  EXPECT_EQ(client.send(top_request()).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(Ranking, RejectsInvalidTopRequests) {
  HttpClient client = load_client();
  const HttpRequest anonymous = without_token(top_request("?limit=0", "0"));
  EXPECT_TRUE(is_error(client.send(anonymous), 401, "unauthorized"));
  EXPECT_TRUE(is_error(client.send(top_request("?limit=101", kRaid)), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(
      is_error(client.send(top_request("", "0")), 400, "invalid_parameter"));
  for (const std::string id : {kRaid, "99999"}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(
        is_error(client.send(top_request("", id)), 404, "event_not_found"));
  }
}

TEST_F(Ranking, RestoresInitialRanking) {
  clear_scores(kUser, kUser);
  ASSERT_EQ(load_client().send(score_request(kUser, kTopScore)).status, 200);
  ASSERT_NO_FATAL_FAILURE(reset_state({"rankings"}));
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
