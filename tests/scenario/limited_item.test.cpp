#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;

constexpr std::int64_t kUser = kLimitedItemUsers.first;
constexpr std::int64_t kOtherUser = kUser + 1;

HttpRequest request(std::int64_t user_id, const std::string& item_id = "1") {
  return {
      .path = "/v1/limited-items/" + item_id,
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}}};
}

class LimitedItem : public ScenarioTest {
 protected:
  // 200 の応答の本文。
  nlohmann::json read(std::int64_t user_id, const std::string& item_id = "1") {
    const HttpResponse response = load_.send(request(user_id, item_id));
    EXPECT_EQ(response.status, 200) << response.body;
    EXPECT_EQ(response.header("content-type"), "application/json");
    return response.json();
  }

  HttpClient load_ = load_client();
  HttpClient admin_ = admin_client();
};

TEST_F(LimitedItem, ShowsReservationOnlyToItsUser) {
  nlohmann::json expected = {{"id", 1},
                             {"item_id", 1100},
                             {"price_paid_gems", 3000},
                             {"stock_total", 100},
                             {"reserved_count", 0},
                             {"sold_count", 0},
                             {"remaining", 100},
                             {"sale_starts_at", "2000-01-01T00:00:00.000Z"},
                             {"sale_ends_at", "2099-12-31T23:59:59.000Z"},
                             {"my_status", "none"}};
  EXPECT_EQ(read(kUser), expected);

  HttpRequest reservation = request(kUser);
  reservation.method = "POST";
  reservation.path += "/reservations";
  ASSERT_EQ(load_.send(reservation).status, 201);
  expected.update({{"reserved_count", 1}, {"remaining", 99}});
  EXPECT_EQ(read(kOtherUser), expected);
  expected["my_status"] = "reserved";
  EXPECT_EQ(read(kUser), expected);
}

TEST_F(LimitedItem, ReturnsValuesChangedByAdmin) {
  const HttpResponse changed = put(admin_, "/admin/limited-items/1",
                                   R"({"stock_total":7,"price_paid_gems":1,)"
                                   R"("sale_starts_at":"2001-01-01T00:00:00Z",)"
                                   R"("sale_ends_at":"2002-01-01T00:00:00Z"})");
  ASSERT_EQ(changed.status, 200) << changed.body;
  const auto item = read(kUser);
  EXPECT_EQ(item["stock_total"], 7);
  EXPECT_EQ(item["price_paid_gems"], 1);
  EXPECT_EQ(item["sale_ends_at"], "2002-01-01T00:00:00.000Z");
}

TEST_F(LimitedItem, ReturnsItemsOutsideSalePeriod) {
  // 3 は販売の前、4 は販売の後
  EXPECT_EQ(read(kUser, "3")["id"], 3);
  EXPECT_EQ(read(kUser, "4")["id"], 4);
}

TEST_F(LimitedItem, RejectsInvalidRequest) {
  HttpRequest without_token = request(kUser, "0");
  without_token.headers.clear();
  const HttpResponse unauthorized = load_.send(without_token);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  for (const std::string id : {"0", "x"}) {
    SCOPED_TRACE(id);
    EXPECT_TRUE(
        is_error(load_.send(request(kUser, id)), 400, "invalid_parameter"));
  }
  EXPECT_TRUE(is_error(load_.send(request(kUser, "99999")), 404,
                       "limited_item_not_found"));
}

TEST_F(LimitedItem, WaitsInjectedDelay) {
  ASSERT_EQ(put(admin_, "/admin/latency",
                R"({"endpoint":"GET /v1/limited-items/{limited_item_id}",)"
                R"("min_ms":200,"max_ms":200})")
                .status,
            200);
  const auto start = std::chrono::steady_clock::now();
  read(kUser);
  EXPECT_GE(std::chrono::steady_clock::now() - start, 200ms);
}

}  // namespace
}  // namespace ghost::scenario
