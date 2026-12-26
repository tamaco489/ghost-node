#include "ghost/user/stamina.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>

namespace ghost::user {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};

TEST(Stamina, RecoversOnePerInterval) {
  struct Case {
    std::chrono::milliseconds elapsed;
    std::int32_t current;
    std::chrono::seconds next;
  };
  for (const Case& c :
       {Case{0s, 10, 300s}, Case{299s, 10, 300s}, Case{299'999ms, 10, 300s},
        Case{300s, 11, 600s}, Case{301s, 11, 600s}, Case{600s, 12, 900s}}) {
    SCOPED_TRACE(c.elapsed.count());
    const Stamina stamina =
      stamina_at({.current = 10, .updated_at = kStart}, kStart + c.elapsed);
    EXPECT_EQ(stamina.current, c.current);
    EXPECT_EQ(stamina.next_recover_at, kStart + c.next);
  }
}

TEST(Stamina, StopsAtMax) {
  const StoredStamina stored{.current = 98, .updated_at = kStart};
  EXPECT_EQ(stamina_at(stored, kStart + 599'999ms).current, 99);
  EXPECT_EQ(
    stamina_at(stored, kStart + 599'999ms).next_recover_at, kStart + 600s
  );
  for (const sim::Clock::TimePoint now :
       {kStart + 600s, kStart + 900s,
        sim::Clock::TimePoint(std::chrono::sys_days{8999y / 12 / 31})}) {
    SCOPED_TRACE(sim::to_utc_text(now));
    const Stamina stamina = stamina_at(stored, now);
    EXPECT_EQ(stamina.current, kMaxStamina);
    EXPECT_EQ(stamina.next_recover_at, std::nullopt);
  }
}

// 回復の回数が int32 に入らない
TEST(Stamina, StopsAtMaxAfterVeryLongTime) {
  const Stamina stamina = stamina_at(
    {.current = 0, .updated_at = std::chrono::sys_days{-20'000y / 1 / 1}},
    std::chrono::sys_days{8999y / 12 / 31}
  );
  EXPECT_EQ(stamina.current, kMaxStamina);
}

TEST(Stamina, DoesNotRecoverFromMaxOrMore) {
  for (const std::int32_t current : {100, 101, 200, 1'000'000'000}) {
    for (const std::chrono::seconds elapsed : {-300s, 0s, 300s, 30'000s}) {
      SCOPED_TRACE(current);
      SCOPED_TRACE(elapsed.count());
      const Stamina stamina = stamina_at(
        {.current = current, .updated_at = kStart}, kStart + elapsed
      );
      EXPECT_EQ(stamina.current, current);
      EXPECT_EQ(stamina.next_recover_at, std::nullopt);
    }
  }
}

TEST(Stamina, DoesNotDecreaseWhenClockGoesBack) {
  for (const std::chrono::seconds elapsed : {-1s, -300s, -300'000s}) {
    SCOPED_TRACE(elapsed.count());
    const Stamina stamina =
      stamina_at({.current = 10, .updated_at = kStart}, kStart + elapsed);
    EXPECT_EQ(stamina.current, 10);
    EXPECT_EQ(stamina.next_recover_at, kStart + 300s);
    EXPECT_EQ(stamina.updated_at, kStart);
  }
}

TEST(Stamina, KeepsRemainderWhenWrittenBack) {
  const Stamina before =
    stamina_at({.current = 10, .updated_at = kStart}, kStart + 450s);
  EXPECT_EQ(before.current, 11);
  EXPECT_EQ(before.updated_at, kStart + 300s);

  // 5 使って書く。残りの 150 秒で、次の 1 が回復する
  const StoredStamina written{
    .current = before.current - 5, .updated_at = before.updated_at
  };
  EXPECT_EQ(stamina_at(written, kStart + 599s).current, 6);
  EXPECT_EQ(stamina_at(written, kStart + 600s).current, 7);
}

TEST(Stamina, DoesNotCarryOverTimeSpentAtMax) {
  const sim::Clock::TimePoint now = kStart + 24h;
  // 初めから満タン、超えている、途中で満タンになった
  for (const std::int32_t current : {100, 105, 99}) {
    SCOPED_TRACE(current);
    const Stamina before =
      stamina_at({.current = current, .updated_at = kStart}, now);
    EXPECT_EQ(before.updated_at, now);

    const StoredStamina written{
      .current = before.current - 10, .updated_at = before.updated_at
    };
    EXPECT_EQ(stamina_at(written, now + 299s).current, written.current);
    EXPECT_EQ(stamina_at(written, now + 300s).current, written.current + 1);
  }
}

}  // namespace
}  // namespace ghost::user
