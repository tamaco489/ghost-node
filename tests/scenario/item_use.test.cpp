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

constexpr std::int64_t kUser = kItemUseUsers.first;
constexpr std::int64_t kOther = kUser + 1;

// 重ねられない武器と、1 個で 10 回復する消費アイテム
constexpr std::int64_t kWeapon = 1001;
constexpr std::int64_t kPotion = 4001;

HttpRequest use_request(const nlohmann::json& item_uid, std::int64_t quantity,
                        std::int64_t user_id = kUser) {
  return {
      .method = "POST",
      .path = "/v1/items/" + item_uid.dump() + "/use",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)},
                  {"Content-Type", "application/json"}},
      .body = nlohmann::json({{"quantity", quantity}}).dump()};
}

HttpRequest discard_request(const nlohmann::json& item_uid,
                            std::int64_t user_id = kUser) {
  return {
      .method = "DELETE",
      .path = "/v1/users/me/inventory/" + item_uid.dump(),
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}}};
}

HttpRequest without_token(HttpRequest request) {
  request.headers.erase("Authorization");
  return request;
}

// requests を、別の接続で同時に送り、ステータスごとの件数を返す。応答を
// 受け取れなかったものは 0 に数える。
std::map<int, int> send_together(const std::vector<HttpRequest>& requests) {
  std::vector<int> statuses(requests.size());
  std::latch ready(static_cast<std::ptrdiff_t>(requests.size()));
  {
    std::vector<std::jthread> threads;
    threads.reserve(requests.size());
    try {
      for (std::size_t i = 0; i < requests.size(); ++i) {
        threads.emplace_back([&, i] {
          ready.arrive_and_wait();
          try {
            statuses[i] = load_client().send(requests[i]).status;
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
  std::map<int, int> counts;
  for (const int status : statuses) {
    ++counts[status];
  }
  return counts;
}

class ItemUse : public ScenarioTest {
 protected:
  // 時刻を止め、その時刻では切れない期限を、使うユーザーに付ける
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:00:00Z"));
    for (const std::int64_t user_id : {kUser, kOther}) {
      change_user(user_id,
                  {{"access_token_expires_at", "2099-12-31T23:59:59Z"},
                   {"inventory", nlohmann::json::array()},
                   {"stamina",
                    {{"current", 0}, {"updated_at", "2030-01-01T00:00:00Z"}}}});
    }
  }

  void set_clock(const std::string& now) {
    ASSERT_EQ(put(admin_, "/admin/clock",
                  nlohmann::json({{"mode", "fixed"}, {"now", now}}).dump())
                  .status,
              200);
  }

  nlohmann::json change_user(std::int64_t user_id,
                             const nlohmann::json& change) {
    const HttpResponse response =
        put(admin_, "/admin/users/" + std::to_string(user_id), change.dump());
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  // 所持品を 1 つの枠だけにし、その番号を返す。
  // 呼ぶ側は item_id に名前の付いた定数を渡すので、取り違えにくい
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  nlohmann::json give(std::int64_t item_id, std::int64_t quantity,
                      std::int64_t user_id = kUser) {
    const auto slot =
        nlohmann::json({{"item_id", item_id}, {"quantity", quantity}});
    return change_user(user_id, {{"inventory", nlohmann::json::array({slot})}})
        .at("inventory")
        .at(0)
        .at("item_uid");
  }

  nlohmann::json get(const std::string& path, std::int64_t user_id = kUser) {
    const HttpResponse response =
        load_.send({.path = path,
                    .headers = {{"Authorization",
                                 "Bearer user-" + std::to_string(user_id)}}});
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  nlohmann::json slots(std::int64_t user_id = kUser) {
    return get("/v1/users/me/inventory", user_id).at("data");
  }

  nlohmann::json stamina() { return get("/v1/users/me/stamina").at("current"); }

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

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
};

TEST_F(ItemUse, UsesItemUntilSlotDisappears) {
  const auto item_uid = give(kPotion, 12);
  EXPECT_EQ(slots().at(0).at("acquired_at"), "2030-01-01T00:00:00.000Z");
  const HttpResponse used = load_.send(use_request(item_uid, 11));
  ASSERT_EQ(used.status, 200) << used.body;
  EXPECT_EQ(used.header("content-type"), "application/json");
  EXPECT_EQ(used.json(), nlohmann::json({{"item_uid", item_uid},
                                         {"remaining_quantity", 1},
                                         {"stamina",
                                          {{"current", 110},
                                           {"max", 100},
                                           {"recover_interval_seconds", 300},
                                           {"next_recover_at", nullptr}}}}));
  EXPECT_EQ(slots().at(0).at("quantity"), 1);
  EXPECT_EQ(stamina(), 110);

  EXPECT_EQ(
      load_.send(use_request(item_uid, 1)).json().at("remaining_quantity"), 0);
  EXPECT_EQ(slots(), nlohmann::json::array());
  EXPECT_EQ(stamina(), 120);
  EXPECT_TRUE(
      is_error(load_.send(use_request(item_uid, 1)), 404, "item_not_found"));
}

// 使ったあとに上限を超えると、超えてからは回復しない。使う前に回復を計算しないと、
// 1 少なくなる。
TEST_F(ItemUse, AddsToStaminaRecoveredUntilUse) {
  const nlohmann::json stamina_change = {
      {"stamina", {{"current", 95}, {"updated_at", "2030-01-01T00:00:00Z"}}}};
  const auto item_uid = give(kPotion, 2);

  change_user(kUser, stamina_change);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:04:59Z"));
  const HttpResponse before = load_.send(use_request(item_uid, 1));
  ASSERT_EQ(before.status, 200) << before.body;
  EXPECT_EQ(before.json().at("stamina").at("current"), 105);

  change_user(kUser, stamina_change);
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:05:00Z"));
  const HttpResponse recovered = load_.send(use_request(item_uid, 1));
  ASSERT_EQ(recovered.status, 200) << recovered.body;
  EXPECT_EQ(recovered.json().at("stamina").at("current"), 106);
}

TEST_F(ItemUse, DiscardsSlot) {
  const auto item_uid = give(kPotion, 12);
  const HttpResponse discarded = load_.send(discard_request(item_uid));
  EXPECT_EQ(discarded.status, 204);
  EXPECT_EQ(discarded.body, "");
  EXPECT_FALSE(discarded.header("content-length"));
  EXPECT_EQ(slots(), nlohmann::json::array());
  EXPECT_TRUE(
      is_error(load_.send(discard_request(item_uid)), 404, "item_not_found"));
}

TEST_F(ItemUse, RejectsWithoutChange) {
  const auto others = give(kPotion, 5, kOther);
  const auto before = slots(kOther);
  EXPECT_TRUE(
      is_error(load_.send(use_request(others, 1)), 404, "item_not_found"));
  EXPECT_TRUE(
      is_error(load_.send(discard_request(others)), 404, "item_not_found"));
  EXPECT_EQ(slots(kOther), before);

  EXPECT_TRUE(is_error(load_.send(use_request(give(kWeapon, 1), 1)), 422,
                       "item_not_usable"));
  const auto item_uid = give(kPotion, 5);
  EXPECT_TRUE(is_error(load_.send(use_request(item_uid, 6)), 422,
                       "insufficient_quantity"));
  EXPECT_TRUE(is_error(load_.send(use_request(item_uid, 100)), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(
      is_error(load_.send(discard_request(0)), 400, "invalid_parameter"));
  EXPECT_TRUE(is_error(load_.send(without_token(use_request(item_uid, 1))), 401,
                       "unauthorized"));
  EXPECT_TRUE(is_error(load_.send(without_token(discard_request(item_uid))),
                       401, "unauthorized"));
  EXPECT_EQ(slots().at(0).at("quantity"), 5);
  EXPECT_EQ(stamina(), 0);
}

TEST_F(ItemUse, NeverUsesMoreThanOwned) {
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    change_user(kUser,
                {{"stamina",
                  {{"current", 0}, {"updated_at", "2030-01-01T00:00:00Z"}}}});
    const auto item_uid = give(kPotion, 50);
    EXPECT_EQ(send_together(std::vector(30, use_request(item_uid, 3))),
              (std::map<int, int>{{200, 16}, {422, 14}}));
    EXPECT_EQ(slots().at(0).at("quantity"), 2);
    EXPECT_EQ(stamina(), 480);
  }
}

TEST_F(ItemUse, DiscardsDuringUse) {
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    change_user(kUser,
                {{"stamina",
                  {{"current", 0}, {"updated_at", "2030-01-01T00:00:00Z"}}}});
    const auto item_uid = give(kPotion, 99);
    auto requests = std::vector(20, use_request(item_uid, 1));
    requests.insert(requests.begin() + 10, discard_request(item_uid));
    auto counts = send_together(requests);
    EXPECT_EQ(counts[204], 1);
    EXPECT_EQ(counts[200] + counts[404], 20) << nlohmann::json(counts);
    EXPECT_EQ(slots(), nlohmann::json::array());
    EXPECT_EQ(stamina(), counts[200] * 10);
  }
}

TEST_F(ItemUse, DatabaseFaultChangesNothing) {
  const auto item_uid = give(kPotion, 5);
  for (const HttpRequest& request :
       {use_request(item_uid, 1), discard_request(item_uid)}) {
    SCOPED_TRACE(request.method);
    ASSERT_EQ(
        put(admin_, "/admin/faults", R"({"target":"database","fail_next":1})")
            .status,
        200);
    EXPECT_TRUE(is_error(load_.send(request), 500, "internal_error"));
    EXPECT_EQ(slots().at(0).at("quantity"), 5);
    EXPECT_EQ(stamina(), 0);
  }
  EXPECT_EQ(load_.send(use_request(item_uid, 1)).status, 200);
  EXPECT_EQ(load_.send(discard_request(item_uid)).status, 204);
}

TEST_F(ItemUse, WaitsForInjectedDelayExceptInvalidRequest) {
  const std::string use = "POST /v1/items/{item_uid}/use";
  const std::string discard = "DELETE /v1/users/me/inventory/{item_uid}";
  const auto weapon = give(kWeapon, 1);
  const auto item_uid = give(kPotion, 5);

  const auto time = [this](const HttpRequest& request, int status) {
    const auto start = SteadyClock::now();
    EXPECT_EQ(load_.send(request).status, status);
    return SteadyClock::now() - start;
  };
  constexpr auto kShort = 100ms;
  ASSERT_NO_FATAL_FAILURE(set_latency(use, kShort));
  ASSERT_NO_FATAL_FAILURE(set_latency(discard, kShort));
  EXPECT_GE(time(use_request(item_uid, 1), 200), kShort);
  EXPECT_GE(time(use_request(item_uid, 99), 422), kShort);
  EXPECT_GE(time(use_request(weapon, 1), 404), kShort);
  EXPECT_GE(time(discard_request(item_uid), 204), kShort);
  EXPECT_GE(time(discard_request(item_uid), 404), kShort);

  constexpr auto kLong = 5s;
  ASSERT_NO_FATAL_FAILURE(set_latency(use, kLong));
  ASSERT_NO_FATAL_FAILURE(set_latency(discard, kLong));
  EXPECT_LT(time(use_request(item_uid, 0), 400), kLong);
  EXPECT_LT(time(without_token(use_request(item_uid, 1)), 401), kLong);
  EXPECT_LT(time(discard_request(0), 400), kLong);
  EXPECT_LT(time(without_token(discard_request(item_uid)), 401), kLong);
}

}  // namespace
}  // namespace ghost::scenario
