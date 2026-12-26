#include "ghost/sim/adjustable_clock.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <latch>
#include <thread>
#include <type_traits>
#include <vector>

namespace ghost::sim {
namespace {

using namespace std::chrono_literals;

constexpr Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr Clock::TimePoint kPast = std::chrono::sys_days{1969y / 7 / 20} + 3ms;

// 手で進める実時間。
class FakeClock final : public Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return now_; }
  void set(TimePoint time) { now_ = time; }

 private:
  TimePoint now_ = kStart;
};

// 読むたびに 1 ミリ秒進む実時間。複数のスレッドから呼べる。
class TickingClock final : public Clock {
 public:
  [[nodiscard]] TimePoint now() const override {
    return kStart + std::chrono::milliseconds{ticks_.fetch_add(1)};
  }

 private:
  mutable std::atomic<int> ticks_ = 0;
};

static_assert(
  !std::is_constructible_v<AdjustableClock, SystemClock>,
  "一時オブジェクトから作れると、参照の先が先に壊れる"
);

TEST(AdjustableClockTest, ReturnsBaseTimeAtFirst) {
  FakeClock base;
  const AdjustableClock clock(base);

  EXPECT_EQ(clock.now(), kStart);
  base.set(kStart + 1ms);
  EXPECT_EQ(clock.now(), kStart + 1ms);
}

TEST(AdjustableClockTest, FixedDoesNotFollowBase) {
  FakeClock base;
  AdjustableClock clock(base);

  clock.set_fixed(kPast);
  EXPECT_EQ(clock.now(), kPast);
  base.set(kStart + 1h);
  EXPECT_EQ(clock.now(), kPast);
}

TEST(AdjustableClockTest, AdvanceAccumulatesAndFollowsBase) {
  FakeClock base;
  AdjustableClock clock(base);

  clock.advance(10s);
  EXPECT_EQ(clock.now(), kStart + 10s);
  base.set(kStart + 5ms);
  EXPECT_EQ(clock.now(), kStart + 10s + 5ms);
  clock.advance(20s);
  EXPECT_EQ(clock.now(), kStart + 30s + 5ms);
  clock.advance(0s);
  EXPECT_EQ(clock.now(), kStart + 30s + 5ms);
}

TEST(AdjustableClockTest, AdvanceFromFixedStartsAtFixedTime) {
  FakeClock base;
  AdjustableClock clock(base);

  // 止める前に進めた分と、止まっている間に進んだ実時間は、どちらも足さない
  clock.advance(100s);
  clock.set_fixed(kPast);
  base.set(kStart + 1h);
  clock.advance(10s);
  EXPECT_EQ(clock.now(), kPast + 10s);
  base.set(kStart + 1h + 5ms);
  EXPECT_EQ(clock.now(), kPast + 10s + 5ms);
}

TEST(AdjustableClockTest, UseRealDiscardsFixedAndOffset) {
  FakeClock base;
  AdjustableClock clock(base);

  clock.set_fixed(kPast);
  clock.use_real();
  EXPECT_EQ(clock.now(), kStart);

  clock.advance(10s);
  clock.use_real();
  EXPECT_EQ(clock.now(), kStart);
  clock.advance(1s);
  EXPECT_EQ(clock.now(), kStart + 1s);
}

TEST(AdjustableClockTest, ReadReturnsLastModeWithTime) {
  FakeClock base;
  AdjustableClock clock(base);
  using Mode = AdjustableClock::Mode;

  const auto expect_read = [&clock](Mode mode, Clock::TimePoint now) {
    const AdjustableClock::Reading reading = clock.read();
    EXPECT_EQ(reading.mode, mode);
    EXPECT_EQ(reading.now, now);
  };
  expect_read(Mode::kReal, kStart);
  clock.set_fixed(kPast);
  expect_read(Mode::kFixed, kPast);
  // 0 秒でも、進めたら offset になる
  clock.advance(0s);
  expect_read(Mode::kOffset, kPast);
  clock.use_real();
  clock.advance(0s);
  expect_read(Mode::kOffset, kStart);
  clock.use_real();
  expect_read(Mode::kReal, kStart);
}

TEST(AdjustableClockTest, ConcurrentAdvancesAreAllCounted) {
  constexpr int kThreads = 4;
  constexpr int kRepeats = 1000;
  const FakeClock base;
  AdjustableClock clock(base);
  std::latch start(kThreads);
  {
    std::vector<std::jthread> threads;
    threads.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i) {
      threads.emplace_back([&clock, &start] {
        start.arrive_and_wait();
        for (int n = 0; n < kRepeats; ++n) {
          clock.advance(1s);
        }
      });
    }
  }
  EXPECT_EQ(clock.now(), kStart + std::chrono::seconds{kThreads * kRepeats});
}

TEST(AdjustableClockTest, ReadersNeverSeeTimeGoBackWhileSwitchingForward) {
  constexpr int kReaders = 4;
  // もとの実時間が進む長さの合計が、1 回に進める 1 時間より短くなる回数にする
  constexpr int kReads = 5000;
  const TickingClock base;
  AdjustableClock clock(base);
  std::latch start(kReaders + 1);
  std::latch finished(kReaders);
  std::vector<int> went_back(kReaders, 0);
  {
    std::vector<std::jthread> threads;
    threads.reserve(kReaders + 1);
    for (int& count : went_back) {
      threads.emplace_back([&clock, &start, &finished, &count] {
        start.arrive_and_wait();
        Clock::TimePoint previous = clock.now();
        for (int n = 0; n < kReads; ++n) {
          const Clock::TimePoint current = clock.now();
          if (current < previous) {
            ++count;
          }
          previous = current;
        }
        finished.count_down();
      });
    }
    threads.emplace_back([&clock, &start, &finished] {
      start.arrive_and_wait();
      Clock::TimePoint time = kStart;
      do {
        time += 1h;
        clock.set_fixed(time);
        clock.advance(0s);
      } while (!finished.try_wait());
    });
  }
  EXPECT_EQ(went_back, std::vector<int>(kReaders, 0));
}

}  // namespace
}  // namespace ghost::sim
