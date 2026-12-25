#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <latch>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

constexpr std::int64_t kUser = kQuestUsers.first;

// 3002 を 1〜3 個、必ず落とす。ほかに 2 種類の候補がある。スタミナを 10 使う
constexpr std::int64_t kQuest = 11;
constexpr std::int64_t kOtherQuest = 10;
constexpr std::int64_t kMissingQuest = 99'999;
constexpr std::int64_t kCertainItem = 3002;
constexpr std::int64_t kMaxStack = 999;

HttpRequest quest_request(const std::string& action,
                          std::int64_t quest_id = kQuest) {
  return {
      .method = "POST",
      .path = "/v1/quests/" + std::to_string(quest_id) + "/" + action,
      .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)}}};
}

HttpRequest without_token(HttpRequest request) {
  request.headers.erase("Authorization");
  return request;
}

nlohmann::json in_progress(std::int64_t quest_id) {
  return {{"quest_id", quest_id}, {"started_at", "2030-01-01T00:00:00.000Z"}};
}

nlohmann::json quantity_of(std::int64_t item_id, std::int64_t quantity) {
  return {{"item_id", item_id}, {"quantity", quantity}};
}

// 同じ request を count 件、別の接続で同時に送る。応答を受け取れなかった
// ものは、ステータスが 0 になる。
std::vector<HttpResponse> send_together(const HttpRequest& request,
                                        std::size_t count) {
  std::vector<HttpResponse> responses(count);
  std::latch ready(static_cast<std::ptrdiff_t>(count));
  {
    std::vector<std::jthread> threads;
    threads.reserve(count);
    try {
      for (std::size_t i = 0; i < count; ++i) {
        threads.emplace_back([&, i] {
          ready.arrive_and_wait();
          try {
            responses[i] = load_client().send(request);
          } catch (const std::exception& error) {
            ADD_FAILURE() << error.what();
          }
        });
      }
    } catch (...) {
      // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
      ready.count_down(static_cast<std::ptrdiff_t>(count - threads.size()));
      throw;
    }
  }
  return responses;
}

std::map<int, int> count_statuses(const std::vector<HttpResponse>& responses) {
  std::map<int, int> counts;
  for (const HttpResponse& response : responses) {
    ++counts[response.status];
  }
  return counts;
}

class Quests : public ScenarioTest {
 protected:
  // 時刻を止め、その時刻では切れない期限を付ける
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:00:00Z"));
    change_user({{"access_token_expires_at", "2099-12-31T23:59:59Z"},
                 {"inventory", nlohmann::json::array()},
                 {"quest_in_progress", nullptr}});
    set_stamina(100);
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

  void set_stamina(int current) {
    change_user(
        {{"stamina",
          {{"current", current}, {"updated_at", "2030-01-01T00:00:00Z"}}}});
  }

  void set_seed(int seed) {
    ASSERT_EQ(
        put(admin_, "/admin/random", nlohmann::json({{"seed", seed}}).dump())
            .status,
        204);
  }

  void set_latency(const std::string& endpoint,
                   std::chrono::milliseconds delay) {
    ASSERT_EQ(put(admin_, "/admin/latency",
                  nlohmann::json({{"endpoint", endpoint},
                                  {"min_ms", delay.count()},
                                  {"max_ms", delay.count()}})
                      .dump())
                  .status,
              200);
  }

  nlohmann::json get(const std::string& path) {
    const HttpResponse response =
        load_.send({.path = path,
                    .headers = {{"Authorization",
                                 "Bearer user-" + std::to_string(kUser)}}});
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  nlohmann::json progress() { return get("/v1/users/me/quests").at("data"); }
  nlohmann::json stamina() { return get("/v1/users/me/stamina").at("current"); }

  // 所持品を、アイテムと数だけの、item_id の昇順の一覧にする。
  nlohmann::json owned() {
    nlohmann::json items = nlohmann::json::array();
    const nlohmann::json body = get("/v1/users/me/inventory");
    for (const auto& slot : body.at("data")) {
      items.push_back(
          {{"item_id", slot.at("item_id")}, {"quantity", slot.at("quantity")}});
    }
    return items;
  }

  nlohmann::json send_ok(const std::string& action) {
    const HttpResponse response = load_.send(quest_request(action));
    EXPECT_EQ(response.status, 200) << response.body;
    EXPECT_EQ(response.header("content-type"), "application/json");
    return response.json();
  }

  // 開始から完了までを 1 回行い、手に入った素材を返す。
  nlohmann::json play() {
    set_stamina(100);
    if (HasFatalFailure()) {
      return {};
    }
    send_ok("start");
    return send_ok("finish").at("drops");
  }

  // 応答を受け取り終えるまでの時間。
  SteadyClock::duration time_of(const HttpRequest& request, int status) {
    const auto start = SteadyClock::now();
    const HttpResponse response = load_.send(request);
    const auto elapsed = SteadyClock::now() - start;
    EXPECT_EQ(response.status, status) << response.body;
    return elapsed;
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
};

TEST_F(Quests, StartsAndFinishes) {
  EXPECT_EQ(progress(), nlohmann::json::array());

  nlohmann::json expected = in_progress(kQuest);
  expected["stamina"] = {{"current", 90},
                         {"max", 100},
                         {"recover_interval_seconds", 300},
                         {"next_recover_at", "2030-01-01T00:05:00.000Z"}};
  EXPECT_EQ(send_ok("start"), expected);
  EXPECT_EQ(stamina(), 90);
  EXPECT_EQ(progress(), nlohmann::json::array({in_progress(kQuest)}));

  const auto finished = send_ok("finish");
  EXPECT_EQ(finished.at("quest_id"), kQuest);
  const auto& drops = finished.at("drops");
  ASSERT_FALSE(drops.empty());
  EXPECT_EQ(drops.at(0).at("item_id"), kCertainItem);
  // 所持品は空だったので、手に入れた数と同じになる
  EXPECT_EQ(owned(), drops);
  EXPECT_EQ(progress(), nlohmann::json::array());
}

// 消費は 10。始める時点までの回復を計算し、足りるかを決める。
TEST_F(Quests, StartsOnceStaminaRecovers) {
  ASSERT_NO_FATAL_FAILURE(set_stamina(9));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:04:59Z"));
  EXPECT_TRUE(is_error(load_.send(quest_request("start")), 422,
                       "insufficient_stamina"));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:05:00Z"));
  EXPECT_EQ(load_.send(quest_request("start")).status, 200);
  EXPECT_EQ(stamina(), 0);
}

TEST_F(Quests, RecordsTimeOfFinish) {
  send_ok("start");
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-02T03:04:05.678Z"));
  send_ok("finish");
  const nlohmann::json inventory = get("/v1/users/me/inventory");
  EXPECT_FALSE(inventory.at("data").empty());
  for (const auto& slot : inventory.at("data")) {
    EXPECT_EQ(slot.at("acquired_at"), "2030-01-02T03:04:05.678Z") << slot;
  }
}

TEST_F(Quests, SameSeedGivesSameDrops) {
  const auto play_all = [this] {
    std::vector<nlohmann::json> drops;
    drops.reserve(10);
    for (int i = 0; i < 10; ++i) {
      drops.push_back(play());
    }
    return drops;
  };
  ASSERT_NO_FATAL_FAILURE(set_seed(1));
  const auto first = play_all();
  EXPECT_NE(play_all(), first);
  ASSERT_NO_FATAL_FAILURE(set_seed(1));
  EXPECT_EQ(play_all(), first);
}

TEST_F(Quests, RetryAfterFailureGivesSameDrops) {
  ASSERT_NO_FATAL_FAILURE(set_seed(1));
  std::vector<nlohmann::json> expected;
  expected.reserve(10);
  for (int i = 0; i < 10; ++i) {
    expected.push_back(play());
  }
  ASSERT_NO_FATAL_FAILURE(set_seed(1));
  for (const nlohmann::json& drops : expected) {
    ASSERT_NO_FATAL_FAILURE(
        change_user({{"inventory", nlohmann::json::array()},
                     {"quest_in_progress", in_progress(kQuest)}}));
    ASSERT_EQ(
        put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
            .status,
        200);
    EXPECT_TRUE(
        is_error(load_.send(quest_request("finish")), 500, "internal_error"));
    // 別のクエストの完了も断られ、乱数を引かない
    EXPECT_TRUE(is_error(load_.send(quest_request("finish", kOtherQuest)), 409,
                         "quest_not_started"));
    EXPECT_EQ(progress(), nlohmann::json::array({in_progress(kQuest)}));
    EXPECT_EQ(owned(), nlohmann::json::array());
    EXPECT_EQ(send_ok("finish").at("drops"), drops);
  }
}

TEST_F(Quests, RejectsWithoutChange) {
  // 開始していない
  EXPECT_TRUE(
      is_error(load_.send(quest_request("finish")), 409, "quest_not_started"));
  ASSERT_NO_FATAL_FAILURE(set_stamina(9));
  EXPECT_TRUE(is_error(load_.send(quest_request("start")), 422,
                       "insufficient_stamina"));
  EXPECT_EQ(progress(), nlohmann::json::array());
  EXPECT_EQ(stamina(), 9);

  // スタミナも足りないが、進行中のものがあることを先に返す
  ASSERT_NO_FATAL_FAILURE(
      change_user({{"quest_in_progress", in_progress(kOtherQuest)}}));
  EXPECT_TRUE(
      is_error(load_.send(quest_request("start")), 409, "quest_in_progress"));
  EXPECT_TRUE(
      is_error(load_.send(quest_request("finish")), 409, "quest_not_started"));

  for (const std::string action : {"start", "finish"}) {
    SCOPED_TRACE(action);
    EXPECT_TRUE(is_error(load_.send(quest_request(action, 0)), 400,
                         "invalid_parameter"));
    EXPECT_TRUE(is_error(load_.send(quest_request(action, kMissingQuest)), 404,
                         "quest_not_found"));
    EXPECT_TRUE(is_error(load_.send(without_token(quest_request(action))), 401,
                         "unauthorized"));
  }
  EXPECT_TRUE(is_error(load_.get("/v1/users/me/quests"), 401, "unauthorized"));

  EXPECT_EQ(progress(), nlohmann::json::array({in_progress(kOtherQuest)}));
  EXPECT_EQ(stamina(), 9);
  EXPECT_EQ(owned(), nlohmann::json::array());
}

TEST_F(Quests, DiscardsPartAboveMaxStack) {
  ASSERT_NO_FATAL_FAILURE(change_user(
      {{"inventory",
        nlohmann::json::array({quantity_of(kCertainItem, kMaxStack - 1)})},
       {"quest_in_progress", in_progress(kQuest)}}));
  EXPECT_EQ(send_ok("finish").at("drops").at(0), quantity_of(kCertainItem, 1));
  EXPECT_EQ(owned().at(0), quantity_of(kCertainItem, kMaxStack));

  // 1 つも加えられなければ、含めない
  ASSERT_NO_FATAL_FAILURE(
      change_user({{"quest_in_progress", in_progress(kQuest)}}));
  const auto finished = send_ok("finish");
  for (const auto& drop : finished.at("drops")) {
    EXPECT_NE(drop.at("item_id"), kCertainItem);
  }
  EXPECT_EQ(owned().at(0), quantity_of(kCertainItem, kMaxStack));
}

TEST_F(Quests, GrantsOnceWhenSentTogether) {
  constexpr std::size_t kSenders = 20;
  const std::map<int, int> expected = {{200, 1}, {409, 19}};
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    ASSERT_NO_FATAL_FAILURE(
        change_user({{"inventory", nlohmann::json::array()}}));
    ASSERT_NO_FATAL_FAILURE(set_stamina(100));
    EXPECT_EQ(count_statuses(send_together(quest_request("start"), kSenders)),
              expected);
    EXPECT_EQ(stamina(), 90);

    const auto responses = send_together(quest_request("finish"), kSenders);
    EXPECT_EQ(count_statuses(responses), expected);
    for (const HttpResponse& response : responses) {
      if (response.status == 200) {
        EXPECT_EQ(owned(), response.json().at("drops"));
      }
    }
    EXPECT_EQ(progress(), nlohmann::json::array());
  }
}

TEST_F(Quests, WaitsForInjectedDelayExceptInvalidRequest) {
  const std::string start = "POST /v1/quests/{quest_id}/start";
  const std::string finish = "POST /v1/quests/{quest_id}/finish";
  constexpr auto kShort = 100ms;
  ASSERT_NO_FATAL_FAILURE(set_latency(start, kShort));
  ASSERT_NO_FATAL_FAILURE(set_latency(finish, kShort));
  EXPECT_GE(time_of(quest_request("start"), 200), kShort);
  EXPECT_GE(time_of(quest_request("start"), 409), kShort);
  EXPECT_GE(time_of(quest_request("finish"), 200), kShort);
  EXPECT_GE(time_of(quest_request("finish"), 409), kShort);
  ASSERT_NO_FATAL_FAILURE(set_stamina(0));
  EXPECT_GE(time_of(quest_request("start"), 422), kShort);

  constexpr auto kLong = 5s;
  ASSERT_NO_FATAL_FAILURE(set_latency(start, kLong));
  ASSERT_NO_FATAL_FAILURE(set_latency(finish, kLong));
  for (const std::string action : {"start", "finish"}) {
    SCOPED_TRACE(action);
    EXPECT_LT(time_of(quest_request(action, 0), 400), kLong);
    EXPECT_LT(time_of(quest_request(action, kMissingQuest), 404), kLong);
    EXPECT_LT(time_of(without_token(quest_request(action)), 401), kLong);
  }
}

TEST_F(Quests, FinishWaitsByDefault) {
  // 遅延だけを既定に戻す
  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["latency"]})"})
                .status,
            204);
  ASSERT_NO_FATAL_FAILURE(
      change_user({{"quest_in_progress", in_progress(kQuest)}}));
  EXPECT_GE(time_of(quest_request("finish"), 200), 10ms);
  EXPECT_GE(time_of(quest_request("finish"), 409), 10ms);
}

TEST_F(Quests, DatabaseFaultChangesNothing) {
  const auto fail_next = [this] {
    ASSERT_EQ(
        put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
            .status,
        200);
  };
  ASSERT_NO_FATAL_FAILURE(fail_next());
  EXPECT_TRUE(
      is_error(load_.send(quest_request("start")), 500, "internal_error"));
  EXPECT_EQ(progress(), nlohmann::json::array());
  EXPECT_EQ(stamina(), 100);

  ASSERT_NO_FATAL_FAILURE(fail_next());
  // クエストがなければ PostgreSQL を使わないので、障害に当たらない
  EXPECT_TRUE(is_error(load_.send(quest_request("start", kMissingQuest)), 404,
                       "quest_not_found"));
  HttpRequest list = quest_request("start");
  list.method = "GET";
  list.path = "/v1/users/me/quests";
  EXPECT_TRUE(is_error(load_.send(list), 500, "internal_error"));
  EXPECT_EQ(progress(), nlohmann::json::array());
}

}  // namespace
}  // namespace ghost::scenario
