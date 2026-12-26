#include "ghost/sim/random.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <latch>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ghost::sim {
namespace {

using Values = std::vector<std::int64_t>;

constexpr std::string_view kDraw = "draw";
constexpr std::string_view kLatency = "latency:GET /v1/health";

Values take(Random& random, std::string_view name, int count) {
  Values values;
  for (int i = 0; i < count; ++i) {
    values.push_back(random.uniform(name, 0, 9999));
  }
  return values;
}

TEST(RandomTest, MatchesExpectedValues) {
  struct Case {
    std::uint64_t seed;
    std::string_view name;
    Values expected;
  };
  const std::vector<Case> cases = {
    {42, "draw", {6893, 1570, 8192, 2822, 3022}},
    {42, "latency:GET /v1/health", {4511, 316, 4670, 9869, 2608}},
    {42, "latency:GET /v1/users/me", {8789, 3119, 4201, 426, 2192}},
    {43, "draw", {4668, 8729, 4755, 4256, 9883}},
  };
  for (const Case& test_case : cases) {
    SCOPED_TRACE(test_case.seed);
    SCOPED_TRACE(test_case.name);
    Random random(test_case.seed);
    EXPECT_EQ(take(random, test_case.name, 5), test_case.expected);
  }
}

TEST(RandomTest, DefaultSeedIs42) {
  Random random;
  EXPECT_EQ(take(random, kDraw, 5), (Values{6893, 1570, 8192, 2822, 3022}));
}

TEST(RandomTest, SeedReturnsLastSeedWithoutDrawing) {
  Random random;
  EXPECT_EQ(random.seed(), Random::kDefaultSeed);
  random.reseed(7);
  EXPECT_EQ(random.seed(), 7U);
  static_cast<void>(random.seed());
  Random fresh(7);
  EXPECT_EQ(take(random, kDraw, 5), take(fresh, kDraw, 5));
}

TEST(RandomTest, StreamsDoNotAffectEachOther) {
  Random random(42);
  Values draws;
  for (int i = 0; i < 5; ++i) {
    SCOPED_TRACE(i);
    static_cast<void>(take(random, kLatency, i * 100));
    draws.push_back(random.uniform(kDraw, 0, 9999));
  }
  EXPECT_EQ(draws, (Values{6893, 1570, 8192, 2822, 3022}));
}

TEST(RandomTest, ReseedRestartsAllStreams) {
  Random random(42);
  static_cast<void>(take(random, kDraw, 3));
  static_cast<void>(take(random, kLatency, 7));

  random.reseed(42);
  EXPECT_EQ(take(random, kDraw, 5), (Values{6893, 1570, 8192, 2822, 3022}));
  EXPECT_EQ(take(random, kLatency, 5), (Values{4511, 316, 4670, 9869, 2608}));

  random.reseed(43);
  EXPECT_EQ(take(random, kDraw, 5), (Values{4668, 8729, 4755, 4256, 9883}));
}

TEST(RandomTest, UniformRedrawsValuesThatWouldBias) {
  // 2^64 を割った余りが 2^62 になる幅。この列では、7 回目に引き直しが起きる。
  constexpr std::int64_t kCount = 3 * (std::int64_t{1} << 61);
  const Values expected = {
    653655325239105037,  554069288182149714,  242984503032164480,
    2681822875754479110, 587128913816909310,  1221019370164072395,
    4554587692077302950, 1841971681978105245,
  };
  Random random(42);
  for (const std::int64_t value : expected) {
    EXPECT_EQ(random.uniform(kDraw, 0, kCount - 1), value);
  }
}

TEST(RandomTest, UniformHandlesLimitsOfInt64) {
  using Limits = std::numeric_limits<std::int64_t>;
  Random random(42);
  // 幅が 2^63 で、符号付きのままでは「最大 - 最小 + 1」があふれる
  EXPECT_EQ(random.uniform(kDraw, Limits::min(), -1), -1652187683974588915);
  EXPECT_EQ(random.uniform(kDraw, Limits::min(), Limits::min()), Limits::min());
  EXPECT_EQ(random.uniform(kDraw, Limits::max(), Limits::max()), Limits::max());
}

TEST(RandomTest, ChanceComparesFirstValueWithRate) {
  EXPECT_FALSE(Random(42).chance(kDraw, 0.41));
  EXPECT_TRUE(Random(42).chance(kDraw, 0.42));
}

TEST(RandomTest, ChanceOfZeroAndOneIsCertainAndStillDraws) {
  Random random(42);
  EXPECT_FALSE(random.chance(kDraw, 0.0));
  EXPECT_TRUE(random.chance(kDraw, 1.0));
  // 2 回引いたので、3 番目の値から続く
  EXPECT_EQ(take(random, kDraw, 3), (Values{8192, 2822, 3022}));

  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    EXPECT_FALSE(random.chance(kDraw, 0.0));
    EXPECT_TRUE(random.chance(kDraw, 1.0));
  }
}

TEST(RandomTest, FractionDrawsOnceAndMatchesChance) {
  Random random(42);
  const double value = random.fraction(kDraw);
  EXPECT_GE(value, 0.41);
  EXPECT_LT(value, 0.42);
  EXPECT_FALSE(Random(42).chance(kDraw, value));
  // 1 回引いたので、2 番目の値から続く
  EXPECT_EQ(take(random, kDraw, 4), (Values{1570, 8192, 2822, 3022}));
}

TEST(RandomTest, ConcurrentDrawsShareOneStream) {
  constexpr int kThreads = 4;
  constexpr int kDraws = 1000;
  Random random(42);
  std::latch start(kThreads);
  std::vector<Values> results(kThreads);
  {
    std::vector<std::jthread> threads;
    threads.reserve(kThreads);
    for (std::vector<std::int64_t>& result : results) {
      threads.emplace_back([&random, &start, &result] {
        start.arrive_and_wait();
        result = take(random, kDraw, kDraws);
      });
    }
  }
  Values actual;
  for (const std::vector<std::int64_t>& result : results) {
    actual.insert(actual.end(), result.begin(), result.end());
  }
  std::ranges::sort(actual);

  // 引いた順番は決まらないが、値の集まりは 1 つのスレッドで引いたときと同じ
  Random single(42);
  Values expected = take(single, kDraw, kThreads * kDraws);
  std::ranges::sort(expected);
  EXPECT_EQ(actual, expected);
}

TEST(RandomTest, ReseedsWhileDrawingAndAddingStreams) {
  constexpr int kDrawers = 4;
  constexpr int kDraws = 500;
  Random random(42);
  std::latch start(kDrawers + 1);
  std::latch drawn(kDrawers);
  std::vector<int> out_of_range(kDrawers, 0);
  {
    std::vector<std::jthread> threads;
    threads.reserve(kDrawers + 1);
    for (int& count : out_of_range) {
      threads.emplace_back([&random, &start, &drawn, &count] {
        start.arrive_and_wait();
        for (int n = 0; n < kDraws; ++n) {
          // 名前を増やしていき、列の追加も同時に起こす
          const std::string added = "latency:" + std::to_string(n / 10);
          for (const std::string_view name : {kDraw, std::string_view(added)}) {
            const std::int64_t value = random.uniform(name, 0, 9999);
            if (value < 0 || value > 9999) {
              ++count;
            }
          }
          static_cast<void>(random.chance(kLatency, 0.5));
        }
        drawn.count_down();
      });
    }
    threads.emplace_back([&random, &start, &drawn] {
      // 引く側は、最初の reseed を待ってから始める
      std::uint64_t seed = 0;
      random.reseed(seed);
      start.arrive_and_wait();
      do {
        ++seed;
        random.reseed(seed);
      } while (!drawn.try_wait());
    });
  }
  EXPECT_EQ(out_of_range, std::vector<int>(kDrawers, 0));

  random.reseed(42);
  EXPECT_EQ(take(random, kDraw, 5), (Values{6893, 1570, 8192, 2822, 3022}));
  EXPECT_EQ(take(random, kLatency, 5), (Values{4511, 316, 4670, 9869, 2608}));
}

}  // namespace
}  // namespace ghost::sim
