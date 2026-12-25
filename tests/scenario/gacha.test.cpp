#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <latch>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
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

constexpr std::int64_t kUser = kGachaUsers.first;

HttpRequest draw_request(int count,
                         const std::optional<std::string>& key = std::nullopt,
                         const std::string& gacha = "1") {
  HttpRequest request{
      .method = "POST",
      .path = "/v1/gacha/" + gacha + "/draws",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)},
                  {"Content-Type", "application/json"}},
      .body = nlohmann::json({{"count", count}}).dump()};
  if (key) {
    request.headers.emplace("Idempotency-Key", *key);
  }
  return request;
}

// ステータスと、エラーなら code。
std::string outcome_of(const HttpResponse& response) {
  std::string status = std::to_string(response.status);
  if (response.status == 200) {
    return status;
  }
  return status + " " +
         response.json().at("error").at("code").get<std::string>();
}

// 引いた順の、アイテムとレアリティ。枠の番号は、引くたびに変わる
std::vector<std::pair<std::int64_t, int>> items_of(
    const HttpResponse& response) {
  std::vector<std::pair<std::int64_t, int>> items;
  const nlohmann::json body = response.json();
  for (const nlohmann::json& item : body.at("items")) {
    items.emplace_back(item.at("item_id").get<std::int64_t>(),
                       item.at("rarity").get<int>());
  }
  return items;
}

class GachaScenario : public ScenarioTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(set_gems(5000, 1000));
  }

  // ジェムを入れ、所持品を空にする。
  // 取り違えると、残高の検査が失敗する
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  void set_gems(std::int64_t paid, std::int64_t free) {
    const HttpResponse response = put(
        admin_, "/admin/users/" + std::to_string(kUser),
        nlohmann::json({{"access_token_expires_at", "2999-12-31T00:00:00Z"},
                        {"wallet", {{"paid_gems", paid}, {"free_gems", free}}},
                        {"inventory", nlohmann::json::array()}})
            .dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  int put_latency(int milliseconds) {
    return put(admin_, "/admin/latency",
               nlohmann::json({{"endpoint", "POST /v1/gacha/{gacha_id}/draws"},
                               {"min_ms", milliseconds},
                               {"max_ms", milliseconds}})
                   .dump())
        .status;
  }

  void set_clock(const std::string& now) {
    const HttpResponse response =
        put(admin_, "/admin/clock",
            nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  HttpResponse get(const std::string& path) {
    return load_.send({.path = path,
                       .headers = {{"Authorization",
                                    "Bearer user-" + std::to_string(kUser)}}});
  }

  std::int64_t of_user(const std::string& select) {
    return database_.integer(select +
                             " WHERE user_id = " + std::to_string(kUser));
  }
  std::int64_t gems() {
    return of_user("SELECT paid_gems + free_gems FROM wallets");
  }
  std::int64_t slots() { return of_user("SELECT count(*) FROM inventories"); }
  std::int64_t histories() { return of_user("SELECT count(*) FROM histories"); }
  // 10 回引いたときの文の履歴の数。投入したデータにも、同じ文がある
  std::int64_t ten_draw_histories() {
    return database_.integer(
        "SELECT count(*) FROM histories WHERE type = 'gacha' AND "
        "summary = 'ガチャ 1 を 10 回引いた' AND user_id = " +
        std::to_string(kUser));
  }

  // requests を同時に送り、応答を同じ順に返す。
  static std::vector<HttpResponse> send_together(
      const std::vector<HttpRequest>& requests) {
    std::vector<HttpResponse> responses(requests.size());
    std::latch ready(static_cast<std::ptrdiff_t>(requests.size()));
    {
      std::vector<std::jthread> threads;
      threads.reserve(requests.size());
      try {
        for (std::size_t i = 0; i < requests.size(); ++i) {
          threads.emplace_back([&, i] {
            ready.arrive_and_wait();
            try {
              responses.at(i) = load_client().send(requests.at(i));
            } catch (const std::exception& error) {
              ADD_FAILURE() << error.what();
            }
          });
        }
      } catch (...) {
        // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
        ready.count_down(
            static_cast<std::ptrdiff_t>(requests.size() - threads.size()));
        throw;
      }
    }
    return responses;
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(GachaScenario, UsesFreeGemsFirstAndGrantsItems) {
  const std::int64_t histories_before = ten_draw_histories();
  const HttpResponse drawn = load_.send(draw_request(10));
  ASSERT_EQ(drawn.status, 200) << drawn.body;
  EXPECT_EQ(drawn.header("content-type"), "application/json");
  const nlohmann::json body = drawn.json();
  EXPECT_EQ(body.at("gacha_id"), 1);
  EXPECT_EQ(body.at("wallet"), get("/v1/users/me/wallet").json());
  EXPECT_EQ(body.at("wallet").at("free_gems"), 0);
  EXPECT_EQ(body.at("wallet").at("paid_gems"), 3000);

  // 引いたアイテムと同じ枠だけが、所持品の一覧に 1 個ずつ増える
  std::map<std::int64_t, std::int64_t> drawn_slots;
  for (const nlohmann::json& item : body.at("items")) {
    EXPECT_EQ(item.size(), 3U) << item;
    drawn_slots.emplace(item.at("item_uid").get<std::int64_t>(),
                        item.at("item_id").get<std::int64_t>());
  }
  std::map<std::int64_t, std::int64_t> owned_slots;
  const nlohmann::json inventory = get("/v1/users/me/inventory").json();
  for (const nlohmann::json& slot : inventory.at("data")) {
    EXPECT_EQ(slot.at("quantity"), 1);
    owned_slots.emplace(slot.at("item_uid").get<std::int64_t>(),
                        slot.at("item_id").get<std::int64_t>());
  }
  EXPECT_EQ(drawn_slots.size(), 10U);
  EXPECT_EQ(drawn_slots, owned_slots);

  EXPECT_EQ(ten_draw_histories(), histories_before + 1);
}

TEST_F(GachaScenario, SameSeedGivesSameItems) {
  using Items = std::vector<std::pair<std::int64_t, int>>;
  const auto draw_with_seed = [this](int seed) -> Items {
    set_gems(0, 3300);
    if (HasFatalFailure()) {
      return {};
    }
    EXPECT_EQ(
        put(admin_, "/admin/random", nlohmann::json({{"seed", seed}}).dump())
            .status,
        204);
    auto items = items_of(load_.send(draw_request(10)));
    for (const auto& item : items_of(load_.send(draw_request(1)))) {
      items.push_back(item);
    }
    return items;
  };
  const Items first = draw_with_seed(7);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(first.size(), 11U);
  const Items same_seed = draw_with_seed(7);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(same_seed, first);
  const Items other_seed = draw_with_seed(8);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_NE(other_seed, first);
}

TEST_F(GachaScenario, RejectsInvalidRequest) {
  HttpRequest without_token = draw_request(1);
  without_token.headers.erase("Authorization");
  const HttpResponse unauthorized = load_.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");

  EXPECT_TRUE(is_error(load_.send(draw_request(1, std::nullopt, "0")), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(is_error(load_.send(draw_request(2)), 400, "invalid_parameter"));
  EXPECT_TRUE(is_error(load_.send(draw_request(1, std::string(65, 'a'))), 400,
                       "invalid_parameter"));
  EXPECT_EQ(gems(), 6000);
}

TEST_F(GachaScenario, IsAvailableOnlyInPeriod) {
  // 2 は開始前、3 は終了済み
  for (const std::string gacha : {"2", "3", "99999"}) {
    SCOPED_TRACE(gacha);
    EXPECT_TRUE(is_error(load_.send(draw_request(1, std::nullopt, gacha)), 404,
                         "gacha_not_found"));
  }
  EXPECT_EQ(gems(), 6000);

  ASSERT_NO_FATAL_FAILURE(set_clock("2000-12-31T23:59:58.999Z"));
  EXPECT_EQ(load_.send(draw_request(1, std::nullopt, "3")).status, 200);
  ASSERT_NO_FATAL_FAILURE(set_clock("2000-12-31T23:59:59Z"));
  EXPECT_EQ(load_.send(draw_request(1, std::nullopt, "3")).status, 404);
  ASSERT_NO_FATAL_FAILURE(set_clock("2099-01-01T00:00:00Z"));
  EXPECT_EQ(load_.send(draw_request(1, std::nullopt, "2")).status, 200);
}

TEST_F(GachaScenario, WaitsOnlyForDrawAndShortage) {
  ASSERT_EQ(put_latency(1000), 200);
  const auto elapsed = [this](const HttpRequest& request,
                              const std::string& outcome) {
    const auto start = SteadyClock::now();
    EXPECT_EQ(outcome_of(load_.send(request)), outcome);
    return SteadyClock::now() - start;
  };
  EXPECT_GE(elapsed(draw_request(10, "wait"), "200"), 1000ms);
  // 残りは 3000 なので、もう 1 回で使い切る
  EXPECT_GE(elapsed(draw_request(10), "200"), 1000ms);
  EXPECT_GE(elapsed(draw_request(1), "422 insufficient_gems"), 1000ms);

  // 待たないことを見る。混んだ環境で遅れても、待った場合と見分けられる幅にする
  ASSERT_EQ(put_latency(3000), 200);
  EXPECT_LT(elapsed(draw_request(10, "wait"), "200"), 2000ms);
  EXPECT_LT(elapsed(draw_request(1, "wait"), "422 idempotency_key_mismatch"),
            2000ms);
  EXPECT_LT(elapsed(draw_request(2), "400 invalid_parameter"), 2000ms);
  EXPECT_LT(elapsed(draw_request(1, std::nullopt, "3"), "404 gacha_not_found"),
            2000ms);
}

TEST_F(GachaScenario, DelaysDoNotAddUpForSameUser) {
  constexpr int kCount = 8;
  ASSERT_EQ(put_latency(1000), 200);
  const auto start = SteadyClock::now();
  const auto responses = send_together(std::vector(kCount, draw_request(1)));
  const auto elapsed = SteadyClock::now() - start;
  for (const HttpResponse& response : responses) {
    EXPECT_EQ(outcome_of(response), "200");
  }
  // ユーザーの行をロックしたまま待つと、1 件ずつ進み、件数 × 1000 ミリ秒掛かる
  EXPECT_GE(elapsed, 1000ms);
  EXPECT_LT(elapsed, 4000ms);
  EXPECT_EQ(gems(), 6000 - 300 * kCount);
  EXPECT_EQ(slots(), kCount);
}

TEST_F(GachaScenario, WaitsByDefault) {
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  const auto start = SteadyClock::now();
  EXPECT_EQ(load_.send(draw_request(1)).status, 200);
  const auto elapsed = SteadyClock::now() - start;
  EXPECT_GE(elapsed, 30ms);
  EXPECT_LT(elapsed, 2000ms);
}

TEST_F(GachaScenario, ReplaysSameKey) {
  const HttpResponse first = load_.send(draw_request(10, "replay"));
  ASSERT_EQ(first.status, 200) << first.body;
  const HttpResponse second = load_.send(draw_request(10, "replay"));
  EXPECT_EQ(second.status, 200);
  EXPECT_EQ(second.header("content-type"), "application/json");
  EXPECT_EQ(second.body, first.body);
  EXPECT_EQ(gems(), 3000);
  EXPECT_EQ(slots(), 10);
}

TEST_F(GachaScenario, ReplaysResponseLostByReset) {
  const auto put_reset_rate = [this](int rate) {
    const HttpResponse response =
        put(admin_, "/admin/latency",
            nlohmann::json({{"endpoint", "POST /v1/gacha/{gacha_id}/draws"},
                            {"min_ms", 0},
                            {"max_ms", 0},
                            {"reset_rate", rate}})
                .dump());
    ASSERT_EQ(response.status, 200) << response.body;
  };
  const std::int64_t histories_before = histories();
  ASSERT_NO_FATAL_FAILURE(put_reset_rate(1));
  // 使い回した接続では、libcurl が送り直すので、新しい接続で送る
  EXPECT_THROW(load_client().send(draw_request(1, "reset")), TransportError);
  // 応答は届かないが、引いた結果は確定している
  EXPECT_EQ(gems(), 5700);
  EXPECT_EQ(slots(), 1);

  // 切断は再送にも掛かるので、先に戻す
  ASSERT_NO_FATAL_FAILURE(put_reset_rate(0));
  const HttpResponse replayed = load_.send(draw_request(1, "reset"));
  ASSERT_EQ(replayed.status, 200) << replayed.body;
  const nlohmann::json body = replayed.json();
  ASSERT_EQ(body.at("items").size(), 1U);
  // 切れる前に付与した枠が返る
  EXPECT_EQ(of_user("SELECT max(item_uid) FROM inventories"),
            body.at("items").at(0).at("item_uid").get<std::int64_t>());
  EXPECT_EQ(gems(), 5700);
  EXPECT_EQ(slots(), 1);
  EXPECT_EQ(histories(), histories_before + 1);
}

TEST_F(GachaScenario, DrawsAgainWithSameKeyAfter24Hours) {
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-01T00:00:00Z"));
  const HttpResponse first = load_.send(draw_request(1, "day"));
  ASSERT_EQ(first.status, 200) << first.body;
  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-01T23:59:59Z"));
  EXPECT_EQ(load_.send(draw_request(1, "day")).body, first.body);
  EXPECT_EQ(gems(), 5700);

  ASSERT_NO_FATAL_FAILURE(set_clock("2026-01-02T00:00:00Z"));
  const HttpResponse second = load_.send(draw_request(1, "day"));
  EXPECT_EQ(second.status, 200) << second.body;
  EXPECT_NE(second.body, first.body);
  EXPECT_EQ(gems(), 5400);
  EXPECT_EQ(slots(), 2);
}

TEST_F(GachaScenario, DatabaseFaultChangesNothingAndReleasesKey) {
  ASSERT_EQ(
      put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
          .status,
      200);
  // DB の障害より前に返すので、残りの回数は減らない
  EXPECT_EQ(load_.send(draw_request(2, "fault")).status, 400);
  EXPECT_EQ(load_.send(draw_request(1, "fault", "3")).status, 404);
  EXPECT_TRUE(
      is_error(load_.send(draw_request(1, "fault")), 500, "internal_error"));
  EXPECT_EQ(gems(), 6000);
  EXPECT_EQ(slots(), 0);

  EXPECT_EQ(load_.send(draw_request(1, "fault")).status, 200);
  EXPECT_EQ(gems(), 5700);
}

TEST_F(GachaScenario, WaitsOnlyForFaultDelayWhenDatabaseFails) {
  ASSERT_EQ(put_latency(3000), 200);
  ASSERT_EQ(put(admin_, "/admin/faults",
                R"({"target":"database","fail_next":1,)"
                R"("latency_ms":{"min":300,"max":300}})")
                .status,
            200);
  auto start = SteadyClock::now();
  EXPECT_TRUE(is_error(load_.send(draw_request(1)), 500, "internal_error"));
  const auto failed = SteadyClock::now() - start;
  EXPECT_GE(failed, 300ms);
  EXPECT_LT(failed, 2000ms);

  // 失敗でなければ、両方を待つ
  ASSERT_EQ(put_latency(300), 200);
  start = SteadyClock::now();
  EXPECT_EQ(load_.send(draw_request(1)).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 600ms);
}

TEST_F(GachaScenario, DatabaseFaultDoesNotShiftDraws) {
  using Items = std::vector<std::pair<std::int64_t, int>>;
  // 遅延の幅を 0 にせず、遅延の乱数も引かせる
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"POST /v1/gacha/{gacha_id}/draws",)"
                R"("min_ms":1,"max_ms":5})")
                .status,
            200);
  const auto draw_after_failures = [this](int failures) -> Items {
    EXPECT_EQ(put(admin_, "/admin/random", R"({"seed":7})").status, 204);
    EXPECT_EQ(
        put(admin_, "/admin/faults",
            nlohmann::json({{"target", "database"}, {"fail_next", failures}})
                .dump())
            .status,
        200);
    for (int i = 0; i < failures; ++i) {
      EXPECT_EQ(load_.send(draw_request(10)).status, 500);
    }
    return items_of(load_.send(draw_request(10)));
  };
  const Items without_failure = draw_after_failures(0);
  EXPECT_EQ(without_failure.size(), 10U);
  EXPECT_EQ(draw_after_failures(2), without_failure);
}

TEST_F(GachaScenario, ReplayDoesNotUseDatabaseFault) {
  const HttpResponse first = load_.send(draw_request(1, "replay-fault"));
  ASSERT_EQ(first.status, 200) << first.body;
  ASSERT_EQ(
      put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
          .status,
      200);
  const HttpResponse replayed = load_.send(draw_request(1, "replay-fault"));
  EXPECT_EQ(replayed.status, 200) << replayed.body;
  EXPECT_EQ(replayed.body, first.body);
  EXPECT_TRUE(is_error(load_.send(draw_request(10, "replay-fault")), 422,
                       "idempotency_key_mismatch"));
  // 残りの 1 回は減っていないので、次に引くと失敗する
  EXPECT_TRUE(is_error(load_.send(draw_request(1)), 500, "internal_error"));
  EXPECT_EQ(gems(), 5700);
  EXPECT_EQ(slots(), 1);
}

TEST_F(GachaScenario, DrawsOnceWhenSameKeyIsSentTogether) {
  // 待っている間に、残りの 9 件が届くようにする
  ASSERT_EQ(put_latency(50), 200);
  const std::int64_t histories_before = histories();
  for (int round = 1; round <= 5; ++round) {
    SCOPED_TRACE(round);
    const HttpRequest request =
        draw_request(1, "together-" + std::to_string(round));
    const auto responses = send_together(std::vector(10, request));
    const std::string body = load_.send(request).body;
    std::map<std::string, int> counts;
    for (const HttpResponse& response : responses) {
      const std::string outcome = outcome_of(response);
      ++counts[outcome];
      if (outcome == "200") {
        EXPECT_EQ(response.body, body);
      }
    }
    EXPECT_GE(counts["200"], 1);
    EXPECT_EQ(counts["200"] + counts["409 idempotency_key_in_use"], 10);
    EXPECT_EQ(gems(), 6000 - 300 * round);
    EXPECT_EQ(slots(), round);
    EXPECT_EQ(histories(), histories_before + round);
  }
}

TEST_F(GachaScenario, NeverOverspendsWhenSentTogether) {
  // 10 回分だけ持たせ、20 件を同時に送る
  ASSERT_NO_FATAL_FAILURE(set_gems(1400, 1600));
  std::map<std::string, int> counts;
  for (const HttpResponse& response :
       send_together(std::vector(20, draw_request(1)))) {
    ++counts[outcome_of(response)];
  }
  EXPECT_EQ(counts, (std::map<std::string, int>{
                        {"200", 10}, {"422 insufficient_gems", 10}}));
  EXPECT_EQ(gems(), 0);
  EXPECT_EQ(slots(), 10);
}

}  // namespace
}  // namespace ghost::scenario
