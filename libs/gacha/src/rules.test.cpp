#include "rules.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ghost::gacha {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2026y / 2 / 1};

master::Gacha make_gacha() {
  return {.id = 1,
          .starts_at = kStart,
          .ends_at = kEnd,
          .price_single = 300,
          .price_ten = 3000,
          .items = {{.item_id = 10, .probability_basis_points = 2500},
                    {.item_id = 20, .probability_basis_points = 0},
                    {.item_id = 30, .probability_basis_points = 7499},
                    {.item_id = 40, .probability_basis_points = 1}}};
}

TEST(IsOpen, FromStartUntilJustBeforeEnd) {
  const master::Gacha gacha = make_gacha();
  EXPECT_FALSE(is_open(gacha, kStart - 1ms));
  EXPECT_TRUE(is_open(gacha, kStart));
  EXPECT_TRUE(is_open(gacha, kEnd - 1ms));
  EXPECT_FALSE(is_open(gacha, kEnd));
}

TEST(PickItem, ComparesWithCumulativeProbability) {
  const master::Gacha gacha = make_gacha();
  // 引いた値と、出るアイテム。確率が 0 のアイテム 20 は出ない
  const std::vector<std::pair<std::int64_t, std::int64_t>> cases = {
      {0, 10}, {2499, 10}, {2500, 30}, {9998, 30}, {9999, 40}};
  for (const auto& [roll, item_id] : cases) {
    SCOPED_TRACE(roll);
    EXPECT_EQ(pick_item(gacha, roll), item_id);
  }
  EXPECT_THROW((void)pick_item(gacha, 10000), std::invalid_argument);
}

TEST(PayGems, UsesFreeGemsFirst) {
  struct Case {
    std::int64_t paid;
    std::int64_t free;
    std::int64_t paid_after;
    std::int64_t free_after;
  };
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  for (const Case& test_case :
       {Case{500, 400, 500, 100}, Case{500, 300, 500, 0},
        Case{500, 299, 499, 0}, Case{300, 0, 0, 0}, Case{1, 299, 0, 0},
        // 足すと 64 ビットを超える
        Case{kMax, kMax, kMax, kMax - 300}}) {
    SCOPED_TRACE(test_case.paid);
    SCOPED_TRACE(test_case.free);
    const auto after = pay_gems(
        {.paid_gems = test_case.paid, .free_gems = test_case.free, .coins = 7},
        300);
    if (!after) {
      ADD_FAILURE() << "足りるのに、足りないと判定した";
      continue;
    }
    EXPECT_EQ(after->paid_gems, test_case.paid_after);
    EXPECT_EQ(after->free_gems, test_case.free_after);
    EXPECT_EQ(after->coins, 7);
  }
}

TEST(PayGems, RejectsShortage) {
  EXPECT_FALSE(
      pay_gems({.paid_gems = 100, .free_gems = 199, .coins = 1000}, 300)
          .has_value());
  EXPECT_TRUE(
      pay_gems({.paid_gems = 0, .free_gems = 0, .coins = 0}, 0).has_value());
}

}  // namespace
}  // namespace ghost::gacha
