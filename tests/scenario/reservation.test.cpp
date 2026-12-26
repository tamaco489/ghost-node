#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <numeric>
#include <set>
#include <string>
#include <vector>

#include "support/concurrent_requests.hpp"
#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/request.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"
#include "support/wait_until.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

const std::string kEndpoint =
  "POST /v1/limited-items/{limited_item_id}/reservations";

// サーバーの競合用のワーカーの数。すべてが行のロックを待つ状態を作るのに使う
constexpr int kContentionWorkers = 16;

constexpr std::int64_t kUser = kReservationUsers.first;

HttpRequest request(std::int64_t user_id, const std::string& item_id = "1") {
  return authorized_request(
    user_id, "POST", "/v1/limited-items/" + item_id + "/reservations"
  );
}

// 同時に送るテスト用の人を、先頭から count 人。
std::vector<std::int64_t> concurrent_users(std::int64_t count) {
  std::vector<std::int64_t> users(static_cast<std::size_t>(count));
  std::iota(users.begin(), users.end(), kConcurrentUsers.first);
  return users;
}

std::vector<std::int64_t> all_concurrent_users() {
  return concurrent_users(kConcurrentUsers.last - kConcurrentUsers.first + 1);
}

// users のそれぞれが、限定アイテム 1 を予約するリクエスト。
std::vector<HttpRequest> requests_from(const std::vector<std::int64_t>& users) {
  std::vector<HttpRequest> requests;
  requests.reserve(users.size());
  for (const std::int64_t user_id : users) {
    requests.push_back(request(user_id));
  }
  return requests;
}

class Reservation : public ScenarioTest {
 protected:
  int put_item(const std::string& body) {
    return put(admin_, "/admin/limited-items/1", body).status;
  }

  std::int64_t reservations() {
    return database_.integer(
      "SELECT count(*) FROM limited_item_reservations "
      "WHERE limited_item_id = 1"
    );
  }

  std::int64_t reserved_count() {
    return database_.integer(
      "SELECT reserved_count FROM limited_item_stocks "
      "WHERE limited_item_id = 1"
    );
  }

  Database database_;
};

TEST_F(Reservation, ReservesOnce) {
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  HttpClient client = load_client();
  const HttpResponse created = client.send(request(kUser));
  ASSERT_EQ(created.status, 201) << created.body;
  EXPECT_EQ(created.header("content-type"), "application/json");
  const std::int64_t id = database_.integer(
    "SELECT id FROM limited_item_reservations WHERE limited_item_id = 1 "
    "AND user_id = " +
    std::to_string(kUser)
  );
  EXPECT_EQ(
    created.json(), nlohmann::json(
                      {{"reservation_id", id},
                       {"limited_item_id", 1},
                       {"reserved_at", "2030-01-02T03:04:05.678Z"}}
                    )
  );

  EXPECT_TRUE(is_error(client.send(request(kUser)), 409, "already_reserved"));
  EXPECT_EQ(reservations(), 1);
  EXPECT_EQ(reserved_count(), 1);
}

TEST_F(Reservation, RejectsInvalidRequest) {
  HttpClient client = load_client();
  const HttpRequest anonymous = without_token(request(kUser, "0"));
  const HttpResponse unauthorized = client.send(anonymous);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(
    is_error(client.send(request(kUser, "0")), 400, "invalid_parameter")
  );
  EXPECT_TRUE(is_error(
    client.send(request(kUser, "99999")), 404, "limited_item_not_found"
  ));
  ASSERT_EQ(put_item(R"({"stock_total":0})"), 200);
  const HttpResponse out_of_stock = client.send(request(kUser));
  EXPECT_TRUE(is_error(out_of_stock, 409, "out_of_stock"));
  EXPECT_EQ(
    out_of_stock.json()["error"]["message"], "limited item 1 is out of stock"
  );
}

// 期間は db/master/limited_items.csv の値。3 は 2099 年に始まる。
TEST_F(Reservation, AcceptsOnlyFromStart) {
  HttpClient client = load_client();
  ASSERT_NO_FATAL_FAILURE(set_clock("2098-12-31T23:59:59Z"));
  EXPECT_TRUE(is_error(client.send(request(kUser, "3")), 409, "not_on_sale"));
  ASSERT_NO_FATAL_FAILURE(set_clock("2099-01-01T00:00:00Z"));
  EXPECT_EQ(client.send(request(kUser, "3")).status, 201);
}

TEST_F(Reservation, WaitsByDefault) {
  // ランキングのスコアは、1 万件を超える行を書くので戻さない
  ASSERT_NO_FATAL_FAILURE(reset_state({"latency"}));
  const SteadyClock::time_point start = SteadyClock::now();
  EXPECT_EQ(load_client().send(request(kUser)).status, 201);
  EXPECT_GE(SteadyClock::now() - start, 10ms);
}

TEST_F(Reservation, WaitsInLockEvenWhenOutOfStock) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kEndpoint, 100ms, 100ms));
  ASSERT_EQ(put_item(R"({"stock_total":1})"), 200);
  // ロックの外で待つと、3 人が同時に待ち、1 人分の長さで終わる
  const SteadyClock::time_point start = SteadyClock::now();
  EXPECT_EQ(
    count_outcomes(send_together(requests_from(concurrent_users(3)))),
    OutcomeCounts({{"201", 1}, {"409 out_of_stock", 2}})
  );
  EXPECT_GE(SteadyClock::now() - start, 300ms);
}

TEST_F(Reservation, NeverOversellsToConcurrentUsers) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kEndpoint, 1ms, 2ms));
  const std::vector<std::int64_t> users = all_concurrent_users();
  ASSERT_EQ(users.size(), 500);
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_EQ(put_item(R"({"stock_total":100,"clear_records":true})"), 200);
    EXPECT_EQ(
      count_outcomes(send_together(requests_from(users))),
      OutcomeCounts({{"201", 100}, {"409 out_of_stock", 400}})
    );
    EXPECT_EQ(reservations(), 100);
    EXPECT_EQ(reserved_count(), 100);
  }
}

TEST_F(Reservation, AcceptsOneOfTwoRequestsFromSameUser) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kEndpoint, 1ms, 2ms));
  constexpr std::int64_t kUsers = 50;
  // 同じ人の 2 件が並ぶ順に送る
  std::vector<std::int64_t> users;
  for (const std::int64_t user_id : concurrent_users(kUsers)) {
    users.insert(users.end(), 2, user_id);
  }
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"limited_items"}));
    const std::vector<SendResult> results = send_together(requests_from(users));
    for (std::size_t i = 0; i < results.size(); i += 2) {
      SCOPED_TRACE(users.at(i));
      EXPECT_EQ(
        std::multiset<std::string>(
          {outcome_of(results.at(i)), outcome_of(results.at(i + 1))}
        ),
        std::multiset<std::string>({"201", "409 already_reserved"})
      );
    }
    EXPECT_EQ(reservations(), kUsers);
    EXPECT_EQ(reserved_count(), kUsers);
  }
}

// 時間ではなく順番で確かめる。
// 予約がすべて行のロックを待っている間に、ほかの処理が終わるか
TEST_F(Reservation, DoesNotBlockOtherEndpoints) {
  Database holder;
  holder.execute("BEGIN");
  holder.execute(
    "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = 1 FOR UPDATE"
  );
  // ワーカーの数より多くして、キューにも残す
  const std::vector<std::int64_t> users =
    concurrent_users(kContentionWorkers + 4);
  ConcurrentRequests pending(requests_from(users));
  ASSERT_TRUE(wait_until([this] {
    return database_.integer(
             "SELECT count(*) FROM pg_stat_activity "
             "WHERE wait_event_type = 'Lock'"
           ) == kContentionWorkers;
  }));

  HttpClient load = load_client();
  for (const std::int64_t user_id : users) {
    SCOPED_TRACE(user_id);
    HttpRequest profile = request(user_id);
    profile.method = "GET";
    profile.path = "/v1/users/me";
    EXPECT_EQ(load.send(profile).status, 200);
    // ユーザーの行をロックするので、予約がユーザーの行をロックしていると待つ
    EXPECT_EQ(
      put(admin_, "/admin/users/" + std::to_string(user_id), "{}").status, 200
    );
  }
  EXPECT_EQ(put(admin_, "/admin/limited-items/2", "{}").status, 200);
  // 失敗してもここで止めず、下のロックを放すところまで進める
  set_latency(kEndpoint, 0ms, 0ms);
  EXPECT_EQ(admin_.get("/metrics").status, 200);
  EXPECT_EQ(pending.completed(), 0);

  holder.execute("ROLLBACK");
  EXPECT_EQ(
    count_outcomes(pending.wait()),
    OutcomeCounts({{"201", kContentionWorkers + 4}})
  );
}

// 予約が、行のロックを持って注入した遅延を待っている間に、読み取りが終わるか。
// ロックを待つ読み取りは、先に並んだ予約の分だけ進んだ数を返す
TEST_F(Reservation, DoesNotBlockReadingItem) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kEndpoint, 200ms, 200ms));
  constexpr int kReservations = 10;
  constexpr int kWaiting = 5;
  ConcurrentRequests pending(requests_from(concurrent_users(kReservations)));
  ASSERT_TRUE(wait_until([this] {
    return database_.integer(
             "SELECT count(*) FROM pg_stat_activity "
             "WHERE wait_event_type = 'Lock'"
           ) >= kWaiting;
  }));

  const std::int64_t before = reserved_count();
  HttpRequest read = request(kUser);
  read.method = "GET";
  read.path = "/v1/limited-items/1";
  const HttpResponse response = load_client().send(read);
  EXPECT_FALSE(pending.done());
  ASSERT_EQ(response.status, 200) << response.body;
  EXPECT_LT(response.json()["reserved_count"], before + kWaiting);
  EXPECT_EQ(
    count_outcomes(pending.wait()), OutcomeCounts({{"201", kReservations}})
  );
}

TEST_F(Reservation, KeepsCountsEqualWhenResetDuringLoad) {
  ASSERT_NO_FATAL_FAILURE(set_latency(kEndpoint, 1ms, 2ms));
  for (int round = 0; round < kConcurrentRounds; ++round) {
    SCOPED_TRACE(round);
    ASSERT_NO_FATAL_FAILURE(reset_state({"limited_items"}));
    ConcurrentRequests pending(requests_from(all_concurrent_users()));
    int resets = 0;
    EXPECT_TRUE(wait_until([&] {
      if (reserved_count() >= 10) {
        reset_state({"limited_items"});
        ++resets;
      }
      return pending.done();
    }));
    OutcomeCounts counts = count_outcomes(pending.wait());
    ASSERT_FALSE(HasFatalFailure());
    // 予約の最中に、1 回は消したか
    EXPECT_GE(resets, 1);
    EXPECT_GT(counts["201"], reserved_count());
    EXPECT_EQ(counts["201"] + counts["409 out_of_stock"], 500)
      << nlohmann::json(counts).dump();
    EXPECT_EQ(reservations(), reserved_count());
  }
}

}  // namespace
}  // namespace ghost::scenario
