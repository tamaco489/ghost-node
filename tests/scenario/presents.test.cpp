#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <latch>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <tuple>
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

constexpr std::int64_t kUser = kPresentUsers.first;

// 99 個まで重ねられるアイテム
constexpr std::int64_t kPotion = 4001;

HttpRequest receive_request() {
  return {
      .method = "POST",
      .path = "/v1/presents/receive-all",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)}}};
}

nlohmann::json coins(std::int64_t quantity) {
  return {{"reward",
           {{"type", "coins"}, {"item_id", nullptr}, {"quantity", quantity}}}};
}

nlohmann::json potion(std::int64_t quantity) {
  return {{"reward",
           {{"type", "item"}, {"item_id", kPotion}, {"quantity", quantity}}}};
}

// 同じプレゼントを count 件並べる。
nlohmann::json repeat(const nlohmann::json& present, std::size_t count) {
  return std::vector(count, present);
}

class Presents : public ScenarioTest {
 protected:
  // 時刻を止め、その時刻では切れない期限を付ける。所持品と通貨は空にする
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:00:00Z"));
    change_user({{"access_token_expires_at", "2099-12-31T23:59:59Z"}});
    set_presents(nlohmann::json::array());
  }

  void set_clock(const std::string& now) {
    ASSERT_EQ(put(admin_, "/admin/clock",
                  nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump())
                  .status,
              200);
  }

  void change_user(const nlohmann::json& change) {
    const HttpResponse response =
        put(admin_, "/admin/users/" + std::to_string(kUser), change.dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  void set_presents(const nlohmann::json& presents) {
    change_user({{"wallet", {{"free_gems", 0}, {"coins", 0}}},
                 {"inventory", nlohmann::json::array()},
                 {"presents", presents}});
  }

  HttpResponse get(const std::string& path) {
    return load_.send({.path = path,
                       .headers = {{"Authorization",
                                    "Bearer user-" + std::to_string(kUser)}}});
  }

  std::int64_t owned_coins() {
    return get("/v1/users/me/wallet").json().at("coins");
  }

  nlohmann::json receive() {
    const HttpResponse response = load_.send(receive_request());
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(Presents, ReadsEveryRowOnceAcrossPages) {
  // 同じ時刻のものを含める
  nlohmann::json presents = repeat(coins(1), 30);
  for (std::size_t i = 0; i < 15; ++i) {
    presents[i * 2]["created_at"] =
        "2029-01-01T00:00:0" + std::to_string(i % 10) + "Z";
  }
  ASSERT_NO_FATAL_FAILURE(set_presents(presents));
  std::vector<std::tuple<std::string, std::int64_t>> keys;
  for (int page = 1; page <= 6; ++page) {
    SCOPED_TRACE(page);
    const HttpResponse response =
        get("/v1/users/me/presents?page_size=7&page=" + std::to_string(page));
    ASSERT_EQ(response.status, 200) << response.body;
    EXPECT_EQ(response.header("content-type"), "application/json");
    const nlohmann::json body = response.json();
    EXPECT_EQ(body.at("pagination"),
              nlohmann::json(
                  {{"page", page}, {"page_size", 7}, {"total_count", 30}}));
    // 最後のページの次は、空になる
    EXPECT_EQ(body.at("data").empty(), page == 6);
    for (const auto& row : body.at("data")) {
      keys.emplace_back(row.at("created_at").get<std::string>(),
                        row.at("id").get<std::int64_t>());
    }
  }
  ASSERT_EQ(keys.size(), 30U);
  // 必ず前の行より小さければ、重複もない
  for (std::size_t i = 1; i < keys.size(); ++i) {
    EXPECT_GT(keys.at(i - 1), keys.at(i)) << i;
  }
}

// 一覧の行と件数は、別の SQL で読む。
TEST_F(Presents, DisappearsFromListAtExpiration) {
  nlohmann::json present = coins(1);
  present["expires_at"] = "2030-01-02T00:00:00Z";
  ASSERT_NO_FATAL_FAILURE(set_presents(repeat(present, 1)));

  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T23:59:59Z"));
  const nlohmann::json before = get("/v1/users/me/presents").json();
  EXPECT_EQ(before.at("data").size(), 1U);
  EXPECT_EQ(before.at("pagination").at("total_count"), 1);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T00:00:00Z"));
  const nlohmann::json expired = get("/v1/users/me/presents").json();
  EXPECT_EQ(expired.at("data").size(), 0U);
  EXPECT_EQ(expired.at("pagination").at("total_count"), 0);
  // 管理 API で日時を省いて入れると、入れた時刻になる
  EXPECT_EQ(before.at("data").at(0).at("created_at"),
            "2030-01-01T00:00:00.000Z");
}

// 待つ時間を決める件数、受け取る行、残りの件数は、別の SQL で読む。
TEST_F(Presents, ReceivesOnlyBeforeExpiration) {
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"POST /v1/presents/receive-all",)"
                R"("min_ms":0,"max_ms":0,"per_unit_ms":1000})")
                .status,
            200);
  nlohmann::json present = coins(1);
  present["expires_at"] = "2030-01-02T00:00:00Z";

  ASSERT_NO_FATAL_FAILURE(set_presents(repeat(present, 1)));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T23:59:59Z"));
  auto start = SteadyClock::now();
  const nlohmann::json before = receive();
  EXPECT_GE(SteadyClock::now() - start, 1000ms);
  EXPECT_EQ(before.at("received_count"), 1);

  // 受け取ったものは消えるので、入れ直す
  ASSERT_NO_FATAL_FAILURE(set_presents(repeat(present, 1)));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T00:00:00Z"));
  start = SteadyClock::now();
  const nlohmann::json expired = receive();
  EXPECT_LT(SteadyClock::now() - start, 1000ms);
  EXPECT_EQ(expired.at("received_count"), 0);
  EXPECT_EQ(expired.at("remaining_count"), 0);
}

// 1 回で受け取れる 100 件より多く入れ、残りの件数を 0 にしない。
TEST_F(Presents, CountsRemainingOnlyBeforeExpiration) {
  nlohmann::json present = coins(1);
  present["expires_at"] = "2030-01-02T00:00:00Z";
  ASSERT_NO_FATAL_FAILURE(set_presents(repeat(present, 101)));

  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T23:59:59Z"));
  const nlohmann::json before = receive();
  EXPECT_EQ(before.at("received_count"), 100);
  EXPECT_EQ(before.at("remaining_count"), 1);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T00:00:00Z"));
  const nlohmann::json expired = receive();
  EXPECT_EQ(expired.at("received_count"), 0);
  EXPECT_EQ(expired.at("remaining_count"), 0);
}

TEST_F(Presents, RecordsTimeOfReceipt) {
  ASSERT_NO_FATAL_FAILURE(set_presents(repeat(potion(1), 1)));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  EXPECT_EQ(receive().at("received_count"), 1);
  EXPECT_EQ(
      get("/v1/users/me/inventory").json().at("data").at(0).at("acquired_at"),
      "2030-01-02T03:04:05.678Z");
  // 受け取った日時は、応答に出ない
  EXPECT_EQ(database_.integer("SELECT count(*) FROM presents WHERE "
                              "received_at = '2030-01-02T03:04:05.678Z' AND "
                              "user_id = " +
                              std::to_string(kUser)),
            1);
}

TEST_F(Presents, ReceivesUpTo100AtOnce) {
  nlohmann::json presents = repeat(coins(10), 149);
  presents.push_back(potion(120));
  ASSERT_NO_FATAL_FAILURE(set_presents(presents));

  EXPECT_EQ(
      receive(),
      nlohmann::json(
          {{"received_count", 100},
           {"remaining_count", 50},
           {"rewards", nlohmann::json::array({coins(1000).at("reward")})}}));
  EXPECT_EQ(owned_coins(), 1000);
  // 上限を超えた分は、報酬に含めない
  EXPECT_EQ(
      receive(),
      nlohmann::json(
          {{"received_count", 50},
           {"remaining_count", 0},
           {"rewards", nlohmann::json::array({coins(490).at("reward"),
                                              potion(99).at("reward")})}}));
  EXPECT_EQ(owned_coins(), 1490);
  const auto slots = get("/v1/users/me/inventory").json().at("data");
  ASSERT_EQ(slots.size(), 1U);
  EXPECT_EQ(slots[0]["item_id"], kPotion);
  EXPECT_EQ(slots[0]["quantity"], 99);
  EXPECT_EQ(receive(), nlohmann::json({{"received_count", 0},
                                       {"remaining_count", 0},
                                       {"rewards", nlohmann::json::array()}}));
  EXPECT_EQ(get("/v1/users/me/presents").json().at("data"),
            nlohmann::json::array());
}

TEST_F(Presents, RejectsInvalidRequest) {
  for (const HttpRequest& request :
       {HttpRequest{.path = "/v1/users/me/presents"},
        HttpRequest{.method = "POST", .path = "/v1/presents/receive-all"}}) {
    SCOPED_TRACE(request.path);
    const HttpResponse response = load_.send(request);
    EXPECT_TRUE(is_error(response, 401, "unauthorized"));
    EXPECT_EQ(response.header("www-authenticate"), "Bearer");
  }
  for (const std::string query :
       {"?page=0", "?page=x", "?page=1&page=1", "?page_size=101"}) {
    SCOPED_TRACE(query);
    EXPECT_TRUE(is_error(get("/v1/users/me/presents" + query), 400,
                         "invalid_parameter"));
  }
}

TEST_F(Presents, ReceivesEachPresentOnceWhenSentTogether) {
  constexpr std::size_t kSenders = 20;
  for (int i = 0; i < 5; ++i) {
    SCOPED_TRACE(i);
    ASSERT_NO_FATAL_FAILURE(set_presents(repeat(coins(10), 150)));
    std::vector<std::int64_t> received(kSenders);
    std::latch ready(kSenders);
    {
      std::vector<std::jthread> threads;
      threads.reserve(kSenders);
      try {
        for (std::size_t sender = 0; sender < kSenders; ++sender) {
          threads.emplace_back([&, sender] {
            ready.arrive_and_wait();
            try {
              received[sender] = load_client()
                                     .send(receive_request())
                                     .json()
                                     .at("received_count");
            } catch (const std::exception& error) {
              ADD_FAILURE() << error.what();
            }
          });
        }
      } catch (...) {
        // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
        ready.count_down(
            static_cast<std::ptrdiff_t>(kSenders - threads.size()));
        throw;
      }
    }
    std::int64_t total = 0;
    for (const std::int64_t count : received) {
      total += count;
    }
    EXPECT_EQ(total, 150);
    EXPECT_EQ(owned_coins(), 1500);
  }
}

TEST_F(Presents, WaitsInProportionToCount) {
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"POST /v1/presents/receive-all",)"
                R"("min_ms":0,"max_ms":0,"per_unit_ms":20})")
                .status,
            200);
  const auto elapsed = [this](const nlohmann::json& presents, int received) {
    set_presents(presents);
    const auto start = SteadyClock::now();
    EXPECT_EQ(receive().at("received_count"), received);
    return SteadyClock::now() - start;
  };
  // 期限が切れたものは、待つ件数に入れない
  nlohmann::json expired = coins(1);
  expired["created_at"] = "2029-01-01T00:00:00Z";
  expired["expires_at"] = "2029-12-31T00:00:00Z";
  nlohmann::json presents = repeat(expired, 100);
  for (int i = 0; i < 5; ++i) {
    presents.push_back(coins(1));
  }
  const auto few = elapsed(presents, 5);
  EXPECT_GE(few, 100ms);
  EXPECT_LT(few, 2000ms);
  // 1 回で受け取る 100 件の分だけ待つ
  const auto many = elapsed(repeat(coins(1), 150), 100);
  EXPECT_GE(many, 2000ms);
  EXPECT_LT(many, 3000ms);
}

TEST_F(Presents, UsesDefaultDelayPerPresent) {
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  ASSERT_NO_FATAL_FAILURE(set_presents(repeat(coins(1), 100)));
  const auto start = SteadyClock::now();
  EXPECT_EQ(receive().at("received_count"), 100);
  EXPECT_GE(SteadyClock::now() - start, 500ms);
}

TEST_F(Presents, DatabaseFaultChangesNothing) {
  ASSERT_NO_FATAL_FAILURE(set_presents(repeat(coins(10), 3)));
  for (const HttpRequest& request :
       {HttpRequest{.path = "/v1/users/me/presents",
                    .headers = receive_request().headers},
        receive_request()}) {
    SCOPED_TRACE(request.path);
    ASSERT_EQ(
        put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
            .status,
        200);
    EXPECT_TRUE(is_error(load_.send(request), 500, "internal_error"));
    EXPECT_EQ(owned_coins(), 0);
  }
  EXPECT_EQ(receive().at("received_count"), 3);
}

}  // namespace
}  // namespace ghost::scenario
