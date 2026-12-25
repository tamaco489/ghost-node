#include "ghost/limited_item/stock.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <nlohmann/json.hpp>

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;

TEST(LimitedItem, ConvertsToResponseBody) {
  const LimitedItem item{
      .id = 9'000'000'000,
      .item_id = 1100,
      .price_paid_gems = 1'000'000'000'000'000,
      .stock_total = 100,
      .reserved_count = 37,
      .sold_count = 20,
      .sale_starts_at = std::chrono::sys_days{2000y / 1 / 1},
      .sale_ends_at = std::chrono::sys_days{2099y / 12 / 31} + 1ms};
  EXPECT_EQ(to_json(item, "reserved"),
            nlohmann::json({{"id", 9'000'000'000},
                            {"item_id", 1100},
                            {"price_paid_gems", 1'000'000'000'000'000},
                            {"stock_total", 100},
                            {"reserved_count", 37},
                            {"sold_count", 20},
                            {"remaining", 63},
                            {"sale_starts_at", "2000-01-01T00:00:00.000Z"},
                            {"sale_ends_at", "2099-12-31T00:00:00.001Z"},
                            {"my_status", "reserved"}}));
}

}  // namespace
}  // namespace ghost::limited_item
