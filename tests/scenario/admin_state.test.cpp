#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <latch>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "support/database.hpp"
#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

constexpr std::int64_t kUser = 81;
static_assert(kAdminStateUsers.first <= kUser &&
              kUser <= kAdminStateUsers.last);

const std::string kUserPath = "/admin/users/" + std::to_string(kUser);
const std::string kItemPath = "/admin/limited-items/1";

// db/master/limited_items.csv の 1 の値
const nlohmann::json kInitialItem = {
    {"id", 1},
    {"item_id", 1100},
    {"price_paid_gems", 3000},
    {"stock_total", 100},
    {"reserved_count", 0},
    {"sold_count", 0},
    {"remaining", 100},
    {"sale_starts_at", "2000-01-01T00:00:00.000Z"},
    {"sale_ends_at", "2099-12-31T23:59:59.000Z"},
    {"my_status", "none"}};

// 限定アイテム 1 と 2 の価格
constexpr std::int64_t kPrice = 3000;

nlohmann::json limited_item(std::int64_t id, const std::string& status) {
  return {{"limited_item_id", id}, {"status", status}};
}

HttpRequest get_request(const std::string& path) {
  return {
      .path = path,
      .headers = {{"Authorization", "Bearer user-" + std::to_string(kUser)}}};
}

HttpRequest post_request(const std::string& path) {
  HttpRequest request = get_request(path);
  request.method = "POST";
  return request;
}

HttpRequest purchase_request(std::int64_t id) {
  return post_request("/v1/limited-items/" + std::to_string(id) + "/purchases");
}

// 200、または 409 already_purchased の形。
std::string outcome_of(const HttpResponse& response) {
  std::string status = std::to_string(response.status);
  if (response.status == 200) {
    return status;
  }
  return status + " " +
         response.json().at("error").at("code").get<std::string>();
}

// sends を別のスレッドで同時に呼び、結果ごとの件数を返す。
std::map<std::string, int> send_together(
    const std::vector<std::function<HttpResponse()>>& sends) {
  std::vector<std::string> outcomes(sends.size());
  std::latch ready(static_cast<std::ptrdiff_t>(sends.size()));
  {
    std::vector<std::jthread> threads;
    threads.reserve(sends.size());
    try {
      for (std::size_t i = 0; i < sends.size(); ++i) {
        threads.emplace_back([&, i] {
          ready.arrive_and_wait();
          try {
            outcomes[i] = outcome_of(sends[i]());
          } catch (const std::exception& error) {
            outcomes[i] = error.what();
          }
        });
      }
    } catch (...) {
      // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
      ready.count_down(
          static_cast<std::ptrdiff_t>(sends.size() - threads.size()));
      throw;
    }
  }
  std::map<std::string, int> counts;
  for (const std::string& outcome : outcomes) {
    ++counts[outcome];
  }
  return counts;
}

class AdminState : public ScenarioTest {
 protected:
  HttpResponse reset(const std::string& body) {
    return admin_.send({.method = "POST",
                        .path = "/admin/reset",
                        .headers = {{"Content-Type", "application/json"}},
                        .body = body});
  }

  // 何も変えずに読む、限定アイテム 1 の今の値
  nlohmann::json item() { return put(admin_, kItemPath, "{}").json(); }

  // 今の時刻。止まっていれば、その時刻から動き始める
  std::string now() {
    return put(admin_, "/admin/clock",
               R"({"mode":"offset","advance_seconds":0})")
        .json()["now"];
  }

  static HttpResponse profile() {
    return load_client().send(get_request("/v1/users/me"));
  }

  // 期限の切れないトークン、paid_gems の有償ジェム、空の所持品にする
  void prepare_buyer(std::int64_t paid_gems) {
    const HttpResponse response =
        put(admin_, kUserPath,
            nlohmann::json({{"access_token_expires_at", "2099-12-31T23:59:59Z"},
                            {"wallet", {{"paid_gems", paid_gems}}},
                            {"inventory", nlohmann::json::array()}})
                .dump());
    ASSERT_EQ(response.status, 200) << response.body;
  }

  HttpResponse put_limited_items(const nlohmann::json& items) {
    return put(admin_, kUserPath,
               nlohmann::json({{"limited_items", items}}).dump());
  }

  // GET の API が返す、限定アイテム 1 の今の値と、kUser の状態
  static nlohmann::json item_of_user() {
    const HttpResponse response =
        load_client().send(get_request("/v1/limited-items/1"));
    EXPECT_EQ(response.status, 200) << response.body;
    return response.json();
  }

  HttpClient admin_ = admin_client();
};

TEST_F(AdminState, ChangesLimitedItemAndResetsIt) {
  EXPECT_EQ(item(), kInitialItem);

  const HttpResponse changed =
      put(admin_, kItemPath,
          R"({"stock_total":7,"price_paid_gems":1,)"
          R"("sale_starts_at":"2030-01-02T09:00:00+09:00",)"
          R"("sale_ends_at":"2030-01-03T00:00:00Z","clear_records":true})");
  EXPECT_EQ(changed.status, 200);
  EXPECT_EQ(changed.header("content-type"), "application/json");
  auto expected = kInitialItem;
  expected.update({{"stock_total", 7},
                   {"remaining", 7},
                   {"price_paid_gems", 1},
                   {"sale_starts_at", "2030-01-02T00:00:00.000Z"},
                   {"sale_ends_at", "2030-01-03T00:00:00.000Z"}});
  EXPECT_EQ(changed.json(), expected);
  EXPECT_EQ(item(), expected);

  const HttpResponse response = reset(R"({"targets":["limited_items"]})");
  EXPECT_EQ(response.status, 204);
  EXPECT_EQ(response.body, "");
  EXPECT_EQ(item(), kInitialItem);
}

TEST_F(AdminState, RejectsInvalidLimitedItemWithoutChange) {
  for (const std::string body :
       {"", R"({"stock_total":1000000001})", R"({"stock_total":1,"x":1})",
        R"({"stock_total":1,"sale_ends_at":"2000-01-01T00:00:00Z"})"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(
        is_error(put(admin_, kItemPath, body), 400, "invalid_parameter"));
  }
  EXPECT_TRUE(is_error(put(admin_, "/admin/limited-items/0", "{}"), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(is_error(put(admin_, "/admin/limited-items/99999", "{}"), 404,
                       "limited_item_not_found"));
  EXPECT_EQ(item(), kInitialItem);
}

TEST_F(AdminState, ExpiresTokenOfUser) {
  nlohmann::json expected = put(admin_, kUserPath, "{}").json();
  expected.update({{"user_id", kUser},
                   {"access_token_expires_at", "2020-01-01T00:00:00.000Z"},
                   {"refresh_token_expires_at", "2099-12-31T23:59:59.000Z"}});
  const HttpResponse expired =
      put(admin_, kUserPath,
          R"({"access_token_expires_at":"2020-01-01T00:00:00Z",)"
          R"("refresh_token_expires_at":"2099-12-31T23:59:59Z"})");
  EXPECT_EQ(expired.status, 200);
  EXPECT_EQ(expired.json(), expected);
  EXPECT_TRUE(is_error(profile(), 401, "token_expired"));

  EXPECT_EQ(put(admin_, kUserPath,
                R"({"access_token_expires_at":"2099-12-31T23:59:59Z"})")
                .status,
            200);
  EXPECT_EQ(profile().status, 200);
}

TEST_F(AdminState, RejectsInvalidUser) {
  for (const std::string body :
       {"", R"({"access_token_expires_at":"2020-01-01"})",
        R"({"access_token_expires_at":"2020-01-01T00:00:00Z","unknown":{}})"}) {
    SCOPED_TRACE(body);
    EXPECT_TRUE(
        is_error(put(admin_, kUserPath, body), 400, "invalid_parameter"));
  }
  EXPECT_TRUE(
      is_error(put(admin_, "/admin/users/0", "{}"), 400, "invalid_parameter"));
  EXPECT_TRUE(is_error(put(admin_, "/admin/users/9223372036854775807", "{}"),
                       404, "user_not_found"));
}

TEST_F(AdminState, ChangesLimitedItemsOfUser) {
  ASSERT_NO_FATAL_FAILURE(prepare_buyer(kPrice));
  const auto expect_state = [this](const std::string& status, int reserved,
                                   int sold) {
    SCOPED_TRACE(status);
    const HttpResponse response =
        put_limited_items(nlohmann::json::array({limited_item(1, status)}));
    ASSERT_EQ(response.status, 200) << response.body;
    nlohmann::json items = nlohmann::json::array();
    if (status != "none") {
      items.push_back(limited_item(1, status));
    }
    EXPECT_EQ(response.json().at("limited_items"), items);
    auto expected = kInitialItem;
    expected.update({{"reserved_count", reserved},
                     {"sold_count", sold},
                     {"remaining", 100 - reserved},
                     {"my_status", status}});
    EXPECT_EQ(item_of_user(), expected);
  };
  HttpClient load = load_client();

  ASSERT_NO_FATAL_FAILURE(expect_state("reserved", 1, 0));
  // 予約の API を送らずに買える
  EXPECT_EQ(load.send(purchase_request(1)).status, 200);
  EXPECT_EQ(item_of_user().at("my_status"), "purchased");
  ASSERT_NO_FATAL_FAILURE(expect_state("none", 0, 0));
  ASSERT_NO_FATAL_FAILURE(expect_state("purchased", 1, 1));
  EXPECT_TRUE(
      is_error(load.send(purchase_request(1)), 409, "already_purchased"));
  ASSERT_NO_FATAL_FAILURE(expect_state("none", 0, 0));
  // もう一度予約できる
  EXPECT_EQ(load.send(post_request("/v1/limited-items/1/reservations")).status,
            201);
}

TEST_F(AdminState, RecordsTimeOfLimitedItemsOfUser) {
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2030-01-02T03:04:05.678Z"})")
                .status,
            200);
  ASSERT_EQ(
      put_limited_items(nlohmann::json::array({limited_item(1, "purchased")}))
          .status,
      200);
  Database database;
  EXPECT_EQ(
      database.integer("SELECT count(*) FROM limited_item_reservations WHERE "
                       "reserved_at = '2030-01-02T03:04:05.678Z' AND "
                       "purchased_at = '2030-01-02T03:04:05.678Z' AND "
                       "limited_item_id = 1 AND user_id = " +
                       std::to_string(kUser)),
      1);
}

TEST_F(AdminState, RejectsLimitedItemsOfUserWithoutChange) {
  ASSERT_NO_FATAL_FAILURE(prepare_buyer(kPrice));
  ASSERT_EQ(put(admin_, kItemPath, R"({"stock_total":0})").status, 200);
  const nlohmann::json before = put(admin_, kUserPath, "{}").json();
  const auto reserved = limited_item(1, "reserved");
  const auto second = limited_item(2, "reserved");

  EXPECT_TRUE(is_error(put_limited_items({reserved, reserved}), 400,
                       "invalid_parameter"));
  EXPECT_TRUE(
      is_error(put_limited_items({second, reserved}), 409, "out_of_stock"));
  const nlohmann::json unknown = {second, limited_item(99'999, "none")};
  EXPECT_TRUE(is_error(put_limited_items(unknown), 422, "unknown_reference"));
  EXPECT_TRUE(is_error(put(admin_, "/admin/users/9223372036854775807",
                           nlohmann::json({{"limited_items", unknown}}).dump()),
                       404, "user_not_found"));
  EXPECT_EQ(put(admin_, kUserPath, "{}").json(), before);
  EXPECT_EQ(
      put(admin_, "/admin/limited-items/2", "{}").json()["reserved_count"], 0);
}

// 同じユーザーの購入と、2 つの限定アイテムの変更を重ねる。ユーザーの行を先に
// ロックすると、デッドロックになり、どちらかが 500 を返す
TEST_F(AdminState, DoesNotDeadlockWithPurchases) {
  constexpr int kChanges = 20;
  constexpr int kPurchases = 2 * kChanges;
  ASSERT_NO_FATAL_FAILURE(prepare_buyer(kPurchases * kPrice));
  // 購入が、在庫の行をロックしてから、ユーザーの行をロックするまでの時間
  ASSERT_EQ(
      put(admin_, "/admin/latency",
          R"({"endpoint":"POST /v1/limited-items/{limited_item_id}/purchases",)"
          R"("min_ms":5,"max_ms":5})")
          .status,
      200);
  const nlohmann::json items = {limited_item(2, "reserved"),
                                limited_item(1, "reserved")};
  ASSERT_EQ(put_limited_items(items).status, 200);

  std::vector<std::function<HttpResponse()>> sends;
  sends.reserve(std::size_t{kChanges} + kPurchases);
  for (int i = 0; i < kChanges; ++i) {
    sends.emplace_back([&items] {
      HttpClient admin = admin_client();
      return put(admin, kUserPath,
                 nlohmann::json({{"limited_items", items}}).dump());
    });
    for (const std::int64_t id : {1, 2}) {
      sends.emplace_back(
          [id] { return load_client().send(purchase_request(id)); });
    }
  }
  std::map<std::string, int> counts = send_together(sends);
  // 変更はすべて 200。購入は、予約済みに戻る前なら 409
  EXPECT_GT(counts["200"], kChanges);
  EXPECT_EQ(counts["200"] + counts["409 already_purchased"],
            kChanges + kPurchases)
      << nlohmann::json(counts).dump();

  // 数が、記録と合うか
  Database database;
  EXPECT_EQ(database.integer(
                "SELECT count(*) FROM limited_item_stocks AS stock WHERE "
                "(reserved_count, sold_count) <> (SELECT count(*), "
                "count(purchased_at) FROM limited_item_reservations AS r "
                "WHERE r.limited_item_id = stock.limited_item_id)"),
            0);
  EXPECT_EQ(database.integer("SELECT sum(reserved_count) "
                             "FROM limited_item_stocks"),
            2);
}

TEST_F(AdminState, AcceptsIdempotencyTarget) {
  ASSERT_EQ(put(admin_, kItemPath, R"({"stock_total":7})").status, 200);
  EXPECT_EQ(reset(R"({"targets":["idempotency"]})").status, 204);
  EXPECT_EQ(item()["stock_total"], 7);
}

TEST_F(AdminState, ResetsEverythingWithoutBody) {
  ASSERT_EQ(put(admin_, kItemPath, R"({"stock_total":7})").status, 200);
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2090-01-01T00:00:00Z"})")
                .status,
            200);
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"GET /v1/health","min_ms":0,"max_ms":0,)"
                R"("reset_rate":1})")
                .status,
            200);
  EXPECT_EQ(reset("").status, 204);
  EXPECT_EQ(item(), kInitialItem);
  EXPECT_LT(now(), "2090");
  EXPECT_EQ(load_client().get("/v1/health").status, 200);
}

TEST_F(AdminState, UnknownTargetResetsNothing) {
  ASSERT_EQ(put(admin_, kItemPath, R"({"stock_total":7})").status, 200);
  ASSERT_EQ(put(admin_, "/admin/clock",
                R"({"mode":"fixed","now":"2090-01-01T00:00:00Z"})")
                .status,
            200);
  for (const std::string target : {"none", "Clock", "limited_item"}) {
    SCOPED_TRACE(target);
    EXPECT_TRUE(is_error(
        reset(R"({"targets":["limited_items","clock",")" + target + R"("]})"),
        400, "invalid_parameter"));
  }
  EXPECT_EQ(item()["stock_total"], 7);
  EXPECT_TRUE(now().starts_with("2090-01-01"));
}

TEST_F(AdminState, IsNotAvailableOnLoadPort) {
  HttpClient load = load_client();
  for (const std::string& path : {kItemPath, kUserPath}) {
    SCOPED_TRACE(path);
    EXPECT_TRUE(is_error(put(load, path, "{}"), 404, "route_not_found"));
  }
  EXPECT_TRUE(is_error(load.send({.method = "POST", .path = "/admin/reset"}),
                       404, "route_not_found"));
}

}  // namespace
}  // namespace ghost::scenario
