#include "ghost/sim/truncate.hpp"

#include <gtest/gtest.h>

#include <chrono>

namespace ghost::sim {
namespace {

// 四捨五入や 0 の向きへの丸めと、区別できる値にする
TEST(FloorToMilliseconds, RoundsTowardPast) {
  using std::chrono::microseconds;
  using std::chrono::milliseconds;
  using Time = std::chrono::sys_time<microseconds>;
  EXPECT_EQ(
    floor_to_milliseconds(Time{microseconds{1999}}),
    Clock::TimePoint{milliseconds{1}}
  );
  EXPECT_EQ(
    floor_to_milliseconds(Time{microseconds{-1}}),
    Clock::TimePoint{milliseconds{-1}}
  );
}

}  // namespace
}  // namespace ghost::sim
