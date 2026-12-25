#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/metrics.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

constexpr std::int64_t kUser = kFaultsUsers.first;
// 予約とトークンの更新で状態が変わる人
constexpr std::int64_t kChangedUser = kFaultsUsers.last;

constexpr auto kDatabaseErrors =
    R"(ghost_node_fault_injections_total{target="database",kind="error"})";

// サーバーの共通用のワーカーの数。すべてをふさげる数を送るのに使う
constexpr int kGeneralWorkers = 16;

HttpRequest profile_request() {
  return {
      .path = "/v1/users/me",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)}}};
}

HttpRequest reservation_request(const std::string& item_id) {
  return {.method = "POST",
          .path = "/v1/limited-items/" + item_id + "/reservations",
          .headers = {{"Authorization",
                       "Bearer user-" + std::to_string(kChangedUser)}}};
}

// done が true を返すまで待つ。期限までに返さなければ false を返す。
bool wait_until(const std::function<bool()>& done) {
  const auto deadline = SteadyClock::now() + 20s;
  while (!done()) {
    if (SteadyClock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

class Faults : public ScenarioTest {
 protected:
  // database の設定を変え、変えたあとの設定を返す。
  nlohmann::json change_database(nlohmann::json fields) {
    fields["target"] = "database";
    const HttpResponse response = put(admin_, "/admin/faults", fields.dump());
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  int remaining() {
    return change_database(nlohmann::json::object()).at("fail_next");
  }

  std::int64_t database_errors() {
    return MetricsSnapshot(admin_).value(kDatabaseErrors);
  }

  // プロフィールを count 回続けて送り、どれが 500 だったかを返す。
  std::vector<bool> send_profiles(int count) {
    std::vector<bool> failures;
    for (int i = 0; i < count; ++i) {
      const int status = load_.send(profile_request()).status;
      EXPECT_TRUE(status == 200 || status == 500) << status;
      failures.push_back(status == 500);
    }
    return failures;
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
};

TEST_F(Faults, FailsExactlyNextRequests) {
  const auto before = database_errors();
  EXPECT_EQ(change_database({{"fail_next", 3}}).at("fail_next"), 3);
  for (int left = 2; left >= 0; --left) {
    SCOPED_TRACE(left);
    EXPECT_TRUE(is_error(load_.send(profile_request()), 500, "internal_error"));
    EXPECT_EQ(remaining(), left);
  }
  EXPECT_EQ(send_profiles(5), std::vector<bool>(5, false));
  EXPECT_EQ(database_errors() - before, 3);
}

// 認証だけで終わるもの、中身の誤り、DB を使わないもの、認証そのものの処理、
// 管理 API には掛けない
TEST_F(Faults, SkipsRequestsThatDoNotReachDatabaseWork) {
  const auto before = database_errors();
  change_database({{"error_rate", 1}, {"fail_next", 5}});

  EXPECT_EQ(load_.get("/v1/users/me").status, 401);
  EXPECT_EQ(load_.send(reservation_request("0")).status, 400);
  EXPECT_EQ(load_.get("/v1/health").status, 200);
  EXPECT_EQ(load_.get("/v1/master/items/1001").status, 200);
  EXPECT_EQ(
      load_
          .send({.method = "POST",
                 .path = "/v1/auth/token/refresh",
                 .body = nlohmann::json(
                             {{"refresh_token",
                               "refresh-" + std::to_string(kChangedUser)}})
                             .dump()})
          .status,
      200);
  EXPECT_EQ(put(admin_, "/admin/users/" + std::to_string(kUser), "{}").status,
            200);
  EXPECT_EQ(remaining(), 5);
  EXPECT_EQ(database_errors() - before, 0);

  EXPECT_EQ(load_.send(profile_request()).status, 500);
  EXPECT_EQ(remaining(), 4);
}

TEST_F(Faults, FailsAtErrorRateAndCountsThem) {
  constexpr int kRequests = 1000;
  // 率 0.1 の 1000 件では、平均が 100 件、標準偏差が
  // sqrt(1000 * 0.1 * 0.9) = 9.5 件。その 4 倍までを許す
  constexpr int kMean = 100;
  constexpr int kTolerance = 38;
  const auto before = database_errors();
  ASSERT_EQ(put(admin_, "/admin/random", R"({"seed":1})").status, 204);
  change_database({{"error_rate", 0.1}});

  int failures = 0;
  for (int i = 0; i < kRequests; ++i) {
    // 401 は、件数に入らない
    if (i % 10 == 0) {
      EXPECT_EQ(load_.get("/v1/users/me").status, 401);
    }
    const int status = load_.send(profile_request()).status;
    EXPECT_TRUE(status == 200 || status == 500) << status;
    failures += status == 500 ? 1 : 0;
  }
  EXPECT_NEAR(failures, kMean, kTolerance);
  EXPECT_EQ(database_errors() - before, failures);
}

TEST_F(Faults, RepeatsFailuresOfSameSeed) {
  change_database({{"error_rate", 0.5}});
  const auto failures = [this](int seed) {
    EXPECT_EQ(
        put(admin_, "/admin/random", R"({"seed":)" + std::to_string(seed) + "}")
            .status,
        204);
    return send_profiles(32);
  };
  const auto first = failures(7);
  EXPECT_EQ(failures(7), first);
  EXPECT_NE(failures(8), first);
}

TEST_F(Faults, WaitsBeforeSuccessAndFailure) {
  constexpr auto kDelay = 300ms;
  change_database(
      {{"latency_ms", {{"min", 300}, {"max", 300}}}, {"fail_next", 1}});
  for (const int expected : {500, 200}) {
    SCOPED_TRACE(expected);
    const auto start = SteadyClock::now();
    EXPECT_EQ(load_.send(profile_request()).status, expected);
    EXPECT_GE(SteadyClock::now() - start, kDelay);
  }
}

// 時間ではなく順番で確かめる。ワーカーの数より多くのリクエストが遅延を待って
// いる間に、ほかの処理が終わるか
TEST_F(Faults, DoesNotHoldWorkersWhileWaiting) {
  constexpr int kPending = kGeneralWorkers + 4;
  // 引いた数を、残りの回数で調べる
  change_database({{"latency_ms", {{"min", 5000}, {"max", 5000}}},
                   {"fail_next", kPending}});
  std::vector<int> statuses(kPending);
  std::atomic<int> completed = 0;
  std::vector<std::jthread> threads;
  threads.reserve(statuses.size());
  for (int& status : statuses) {
    threads.emplace_back([&status, &completed] {
      try {
        status = load_client().send(profile_request()).status;
      } catch (const TransportError&) {
        status = -1;
      }
      ++completed;
    });
  }
  // すべてが引き終え、遅延を待ち始めるまで待つ
  EXPECT_TRUE(wait_until([this] { return remaining() == 0; }));

  change_database({{"latency_ms", {{"min", 0}, {"max", 0}}}});
  EXPECT_EQ(load_.get("/v1/health").status, 200);
  EXPECT_EQ(load_.get("/v1/master/items/1001").status, 200);
  EXPECT_EQ(admin_.get("/metrics").status, 200);
  EXPECT_EQ(put(admin_, "/admin/users/" + std::to_string(kUser), "{}").status,
            200);
  // ワーカーと接続が空いていれば、DB を使う処理も進む
  EXPECT_EQ(load_.send(profile_request()).status, 200);
  EXPECT_EQ(completed, 0);

  threads.clear();
  EXPECT_EQ(statuses, std::vector<int>(kPending, 500));
}

TEST_F(Faults, FailsReservationBeforeLock) {
  Database holder;
  holder.execute("BEGIN");
  holder.execute(
      "SELECT 1 FROM limited_item_stocks WHERE limited_item_id = 1 FOR UPDATE");
  change_database({{"fail_next", 1}});
  // ロックを待つと、lock_timeout でも 500 になる。引いた失敗だと、件数で分かる
  const auto before = database_errors();
  const auto start = SteadyClock::now();
  EXPECT_TRUE(
      is_error(load_.send(reservation_request("1")), 500, "internal_error"));
  EXPECT_LT(SteadyClock::now() - start, 3s);
  EXPECT_EQ(database_errors() - before, 1);
  holder.execute("ROLLBACK");
  EXPECT_EQ(load_.send(reservation_request("1")).status, 201);
}

TEST_F(Faults, ResetRestoresDefaults) {
  for (const std::string body :
       {R"({"target":"payment","timeout_rate":1,"fail_next":1})",
        R"({"target":"store","error_rate":1,"fail_next":1})",
        R"({"target":"room_allocator","error_rate":1,"fail_next":1})",
        R"({"target":"database","error_rate":1,"fail_next":1})"}) {
    ASSERT_EQ(put(admin_, "/admin/faults", body).status, 200);
  }
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .body = R"({"targets":["faults"]})"})
                .status,
            204);

  const auto state = [](const std::string& target, int min_ms, int max_ms,
                        double error_rate, double timeout_rate) {
    return nlohmann::json({{"target", target},
                           {"latency_ms", {{"min", min_ms}, {"max", max_ms}}},
                           {"error_rate", error_rate},
                           {"timeout_rate", timeout_rate},
                           {"fail_next", 0}});
  };
  for (const auto& expected : {state("payment", 200, 800, 0.02, 0.005),
                               state("store", 300, 1500, 0.01, 0),
                               state("room_allocator", 100, 500, 0, 0),
                               state("database", 0, 0, 0, 0)}) {
    SCOPED_TRACE(expected["target"]);
    const HttpResponse response =
        put(admin_, "/admin/faults",
            nlohmann::json({{"target", expected["target"]}}).dump());
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(response.json(), expected);
  }
  EXPECT_EQ(send_profiles(3), std::vector<bool>(3, false));
}

TEST_F(Faults, RejectsInvalidBodiesWithoutChange) {
  for (const std::string body :
       {R"({"fail_next":1})", R"({"target":"none","fail_next":1})",
        R"({"target":"database","fail_next":1,"unknown":1})",
        R"({"target":"database","fail_next":1,"timeout_rate":0})",
        R"({"target":"database","fail_next":1,"error_rate":1.1})",
        R"({"target":"database","fail_next":1,"latency_ms":{"min":2,"max":1}})",
        R"({"target":"database","fail_next":1000000001})",
        R"({"target":"payment","error_rate":0.6,"timeout_rate":0.6})"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(
        is_error(put(admin_, "/admin/faults", body), 400, "invalid_parameter"));
  }
  EXPECT_EQ(remaining(), 0);
  EXPECT_TRUE(
      is_error(put(load_, "/admin/faults", "{}"), 404, "route_not_found"));
}

}  // namespace
}  // namespace ghost::scenario
