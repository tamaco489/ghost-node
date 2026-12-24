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

  const auto before = std::chrono::system_clock::now();
  const auto actual = clock.now();
  const auto after = std::chrono::system_clock::now();

  EXPECT_GE(actual, before - kTolerance);
  EXPECT_LE(actual, after + kTolerance);
}

}  // namespace
}  // namespace ghost::sim
