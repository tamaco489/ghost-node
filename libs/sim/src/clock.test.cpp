#include "ghost/sim/clock.hpp"

#include <gtest/gtest.h>

#include <chrono>

namespace ghost::sim {
namespace {

TEST(SystemClockTest, ReturnsCurrentSystemTime) {
  // OS の時刻は、補正で戻ることがある。
  // 順序ではなく、大きくずれていないことを見る
  constexpr auto kTolerance = std::chrono::hours{1};
  const SystemClock system_clock;
  const Clock& clock = system_clock;

  // NOLINTBEGIN(bugprone-unsafe-functions): 本物の時刻と比べる
  const std::chrono::system_clock::time_point before =
    std::chrono::system_clock::now();
  const Clock::TimePoint actual = clock.now();
  const std::chrono::system_clock::time_point after =
    std::chrono::system_clock::now();
  // NOLINTEND(bugprone-unsafe-functions)

  EXPECT_GE(actual, before - kTolerance);
  EXPECT_LE(actual, after + kTolerance);
}

TEST(JapanDateTest, ChangesAtFifteenOClockUtc) {
  using namespace std::chrono_literals;
  constexpr Clock::TimePoint kMidnight =
    std::chrono::sys_days{2026y / 1 / 1} + 15h;

  EXPECT_TRUE(japan_date(kMidnight - 1ms) == 2026y / 1 / 1);
  EXPECT_TRUE(japan_date(kMidnight) == 2026y / 1 / 2);
}

TEST(JapanDateTest, ChangesAtFifteenOClockUtcBefore1970) {
  using namespace std::chrono_literals;
  constexpr Clock::TimePoint kMidnight =
    std::chrono::sys_days{1969y / 12 / 30} + 15h;

  EXPECT_TRUE(japan_date(kMidnight - 1ms) == 1969y / 12 / 30);
  EXPECT_TRUE(japan_date(kMidnight) == 1969y / 12 / 31);
}

TEST(ToUtcTextTest, WritesUtcWithMilliseconds) {
  using namespace std::chrono_literals;
  constexpr Clock::TimePoint kMidnight = std::chrono::sys_days{2026y / 1 / 2};

  EXPECT_EQ(to_utc_text(kMidnight), "2026-01-02T00:00:00.000Z");
  EXPECT_EQ(
    to_utc_text(kMidnight + 13h + 4min + 5s + 6ms), "2026-01-02T13:04:05.006Z"
  );
  EXPECT_EQ(to_utc_text(kMidnight - 1ms), "2026-01-01T23:59:59.999Z");
}

}  // namespace
}  // namespace ghost::sim
