#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/request.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

using namespace std::chrono_literals;

constexpr std::int64_t kUser = kLimitedItemUsers.first;
constexpr std::int64_t kOtherUser = kUser + 1;

HttpRequest request(std::int64_t user_id, const std::string& item_id = "1") {
  return authorized_request(user_id, "GET", "/v1/limited-items/" + item_id);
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

TEST_F(LimitedItem, ReturnsItemsOutsideSalePeriod) {
  // 3 は販売の前、4 は販売の後
  EXPECT_EQ(read(kUser, "3")["id"], 3);
  EXPECT_EQ(read(kUser, "4")["id"], 4);
}

TEST_F(LimitedItem, RejectsInvalidRequest) {
  const HttpRequest anonymous = without_token(request(kUser, "0"));
  const HttpResponse unauthorized = load_.send(anonymous);
  EXPECT_TRUE(is_error(unauthorized, 401, "unauthorized"));
  EXPECT_EQ(unauthorized.header("www-authenticate"), "Bearer");
  EXPECT_TRUE(
      is_error(load_.send(request(kUser, "0")), 400, "invalid_parameter"));
  EXPECT_TRUE(is_error(load_.send(request(kUser, "99999")), 404,
                       "limited_item_not_found"));
}

TEST_F(LimitedItem, WaitsForInjectedDelay) {
  ASSERT_NO_FATAL_FAILURE(
      set_latency("GET /v1/limited-items/{limited_item_id}", 200ms));
  const auto start = std::chrono::steady_clock::now();
  read(kUser);
  EXPECT_GE(std::chrono::steady_clock::now() - start, 200ms);
}

}  // namespace
}  // namespace ghost::scenario
