#include "ghost/login_bonus/state.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>

namespace ghost::login_bonus {
namespace {

using namespace std::chrono_literals;

constexpr std::chrono::sys_days kToday{2026y / 3 / 1};

TEST(LoginBonusState, StartsFromOneWithoutLastDate) {
  EXPECT_EQ(next_consecutive_days(
                {.last_date = std::nullopt, .consecutive_days = 0}, kToday),
            1);
  // 管理 API で、日数だけを設定した状態
  EXPECT_EQ(next_consecutive_days(
                {.last_date = std::nullopt, .consecutive_days = 5}, kToday),
            1);
}

TEST(LoginBonusState, CountsUpOnlyFromYesterday) {
  struct Case {
    std::chrono::sys_days last_date;
    std::optional<std::int32_t> expected;
  };
  for (const Case& test : {
           Case{.last_date = kToday - std::chrono::days{365}, .expected = 1},
           Case{.last_date = kToday - std::chrono::days{2}, .expected = 1},
           // 月をまたいでも、前の日になる
           Case{.last_date = 2026y / 2 / 28, .expected = 8},
           Case{.last_date = kToday, .expected = std::nullopt},
           // 時刻を前の日に戻したとき
           Case{.last_date = kToday + std::chrono::days{1},
                .expected = std::nullopt},
           Case{.last_date = kToday + std::chrono::days{365},
                .expected = std::nullopt},
       }) {
    SCOPED_TRACE((test.last_date - kToday).count());
    EXPECT_EQ(next_consecutive_days(
                  {.last_date = test.last_date, .consecutive_days = 7}, kToday),
              test.expected);
  }
}

}  // namespace
}  // namespace ghost::login_bonus
