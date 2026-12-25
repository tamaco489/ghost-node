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

constexpr std::int64_t kUser = kReceiptUsers.first;

constexpr auto kStoreErrors =
    R"(ghost_node_fault_injections_total{target="store",kind="error"})";

HttpRequest verify_request(const std::string& receipt,
                           const std::string& store = "apple") {
  return {
      .method = "POST",
      .path = "/v1/shop/receipts/verify",
      .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)},
                  {"Content-Type", "application/json"}},
      .body = nlohmann::json({{"store", store}, {"receipt", receipt}}).dump()};
}

class Receipts : public ScenarioTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    const HttpResponse response =
        put(admin_, "/admin/users/" + std::to_string(kUser),
            R"({"wallet":{"paid_gems":5,"free_gems":6,"coins":7}})");
    ASSERT_EQ(response.status, 200) << response.body;
  }

  void change_store(nlohmann::json fields) {
    fields["target"] = "store";
    const HttpResponse response = put(admin_, "/admin/faults", fields.dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  std::int64_t paid_gems() {
    return load_
        .send({.path = "/v1/users/me/wallet",
               .headers = {{"Authorization",
                            "Bearer user-" + std::to_string(kUser)}}})
        .json()
        .at("paid_gems");
  }

  HttpClient admin_ = admin_client();
  HttpClient load_ = load_client();
  Database database_;
};

TEST_F(Receipts, GrantsOnceUntilReset) {
  const HttpRequest request = verify_request("gems_1200:a:b");
  const HttpResponse response = load_.send(request);
  ASSERT_EQ(response.status, 200) << response.body;
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_EQ(
      response.json(),
      nlohmann::json(
          {{"product_id", "gems_1200"},
           {"granted_paid_gems", 1200},
           {"wallet", {{"paid_gems", 1205}, {"free_gems", 6}, {"coins", 7}}}}));
  EXPECT_TRUE(is_error(load_.send(request), 409, "receipt_already_used"));
  EXPECT_EQ(paid_gems(), 1205);

  ASSERT_EQ(admin_
                .send({.method = "POST",
                       .path = "/admin/reset",
                       .headers = {{"Content-Type", "application/json"}},
                       .body = R"({"targets":["receipts"]})"})
                .status,
            204);
  EXPECT_EQ(load_.send(request).status, 200);
  EXPECT_EQ(paid_gems(), 2405);
}

TEST_F(Receipts, RecordsTimeOfVerification) {
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-02T03:04:05.678Z"})")
                .status,
            200);
  const HttpResponse response = load_.send(verify_request("gems_120:time"));
  ASSERT_EQ(response.status, 200) << response.body;
  // 検証した日時は、応答に出ない
  EXPECT_EQ(database_.integer("SELECT count(*) FROM receipts WHERE "
                              "receipt = 'gems_120:time' AND "
                              "verified_at = '2030-01-02T03:04:05.678Z' AND "
                              "user_id = " +
                              std::to_string(kUser)),
            1);
}

TEST_F(Receipts, RejectsInvalidRequest) {
  HttpRequest without_token = verify_request("gems_120:a");
  without_token.headers.clear();
  const HttpResponse unauthorized = load_.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(is_error(load_.send(verify_request("gems_120:a", "steam")), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(is_error(load_.send(verify_request("gems_120: ")), 400,
                       "invalid_parameter"));
  for (const std::string receipt : {"gems_120", "gems_120:", "gems_1:a"}) {
    SCOPED_TRACE(receipt);
    EXPECT_TRUE(
        is_error(load_.send(verify_request(receipt)), 422, "invalid_receipt"));
  }
  EXPECT_EQ(paid_gems(), 5);
}

TEST_F(Receipts, StoreFailureIsCountedAndCanBeSentAgain) {
  ASSERT_NO_FATAL_FAILURE(change_store(
      {{"latency_ms", {{"min", 200}, {"max", 200}}}, {"fail_next", 1}}));
  const auto before = MetricsSnapshot(admin_).value(kStoreErrors);
  const HttpRequest request = verify_request("gems_600:a");
  auto start = SteadyClock::now();
  EXPECT_TRUE(is_error(load_.send(request), 503, "store_unavailable"));
  EXPECT_GE(SteadyClock::now() - start, 200ms);
  EXPECT_EQ(paid_gems(), 5);
  start = SteadyClock::now();
  EXPECT_EQ(load_.send(request).status, 200);
  EXPECT_GE(SteadyClock::now() - start, 200ms);
  EXPECT_EQ(paid_gems(), 605);
  EXPECT_EQ(MetricsSnapshot(admin_).value(kStoreErrors) - before, 1);
}

TEST_F(Receipts, GrantsOnceWhenSentTogether) {
  constexpr std::size_t kSenders = 10;
  // どのリクエストも、使用済みになる前にストアを呼ぶ
  ASSERT_NO_FATAL_FAILURE(
      change_store({{"latency_ms", {{"min", 500}, {"max", 500}}}}));
  std::vector<int> statuses(kSenders);
  std::latch ready(kSenders);
  {
    std::vector<std::jthread> threads;
    threads.reserve(kSenders);
    try {
      for (std::size_t i = 0; i < kSenders; ++i) {
        threads.emplace_back([&, i] {
          ready.arrive_and_wait();
          try {
            statuses[i] =
                load_client().send(verify_request("gems_120:same")).status;
          } catch (const std::exception& error) {
            ADD_FAILURE() << error.what();
          }
        });
      }
    } catch (...) {
      // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
      ready.count_down(static_cast<std::ptrdiff_t>(kSenders - threads.size()));
      throw;
    }
  }
  std::map<int, int> counts;
  for (const int status : statuses) {
    ++counts[status];
  }
  EXPECT_EQ(counts, (std::map<int, int>{{200, 1}, {409, 9}}));
  EXPECT_EQ(paid_gems(), 125);
}

}  // namespace
}  // namespace ghost::scenario
