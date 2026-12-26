#include "ghost/ranking/top_cache.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace ghost::ranking {
namespace {

using namespace std::chrono_literals;
using AggregationPtr = std::shared_ptr<TopCache::Aggregation>;

constexpr sim::Clock::TimePoint kNow = std::chrono::sys_days{2026y / 6 / 1};

std::shared_ptr<const Top> make_top(
  sim::Clock::TimePoint aggregated_at,
  std::int64_t event_id = 1
) {
  return std::make_shared<const Top>(
    Top{.event_id = event_id, .aggregated_at = aggregated_at, .entries = {}}
  );
}

// 集計する役目を受け取り、すぐに終える。
void fill(TopCache& cache, const std::shared_ptr<const Top>& top) {
  const TopCache::Lookup found = cache.find(top->event_id, top->aggregated_at);
  ASSERT_NE(found.aggregation, nullptr);
  found.aggregation->complete(top);
}

TEST(TopCache, GivesAggregationToOnlyOneUntilItEnds) {
  TopCache cache;
  TopCache::Lookup first = cache.find(1, kNow);
  EXPECT_EQ(first.top, nullptr);
  ASSERT_NE(first.aggregation, nullptr);
  const TopCache::Lookup second = cache.find(1, kNow);
  EXPECT_EQ(second.top, nullptr);
  EXPECT_EQ(second.aggregation, nullptr);
  // ほかのイベントは待たせない
  EXPECT_NE(cache.find(2, kNow).aggregation, nullptr);

  const std::shared_ptr<const Top> top = make_top(kNow);
  first.aggregation->complete(top);
  // 役目を終えたものが残っていても、壊れても、次の役目に影響しない
  const TopCache::Lookup third = cache.find(1, kNow + kTopCacheLifetime);
  EXPECT_NE(third.aggregation, nullptr);
  first.aggregation.reset();
  EXPECT_EQ(cache.find(1, kNow + kTopCacheLifetime).aggregation, nullptr);
}

TEST(TopCache, ExpiresAfterLifetimeOrWhenClockGoesBack) {
  struct Case {
    std::chrono::milliseconds elapsed;
    bool expired;
  };
  for (const auto& [elapsed, expired] :
       {Case{0ms, false}, Case{29'999ms, false}, Case{30'000ms, true},
        Case{-1ms, true}}) {
    SCOPED_TRACE(elapsed.count());
    TopCache cache;
    const std::shared_ptr<const Top> top = make_top(kNow);
    ASSERT_NO_FATAL_FAILURE(fill(cache, top));
    const TopCache::Lookup found = cache.find(1, kNow + elapsed);
    EXPECT_EQ(found.top, top);
    EXPECT_EQ(found.aggregation != nullptr, expired);
    // 集計の間のほかの処理には、古い結果を渡す
    const TopCache::Lookup other = cache.find(1, kNow + elapsed);
    EXPECT_EQ(other.top, top);
    EXPECT_EQ(other.aggregation, nullptr);
  }
}

TEST(TopCache, WakesEveryWaiterWhenAggregationCompletesOrFails) {
  for (const bool completes : {true, false}) {
    SCOPED_TRACE(completes);
    TopCache cache;
    TopCache::Lookup found = cache.find(1, kNow);
    int woken = 0;
    for (int i = 0; i < 3; ++i) {
      cache.wait(1, [&woken] { ++woken; });
    }
    EXPECT_EQ(woken, 0);
    if (completes) {
      found.aggregation->complete(make_top(kNow));
    }
    found.aggregation.reset();
    EXPECT_EQ(woken, 3);
    EXPECT_EQ(cache.find(1, kNow).aggregation == nullptr, completes);
  }
}

TEST(TopCache, WakesAtOnceWhenNobodyIsAggregating) {
  TopCache cache;
  bool woken = false;
  cache.wait(1, [&woken] { woken = true; });
  EXPECT_TRUE(woken);
}

// 失敗したときに古い結果があれば、残す
TEST(TopCache, KeepsOldResultWhenAggregationFails) {
  TopCache cache;
  const std::shared_ptr<const Top> top = make_top(kNow);
  ASSERT_NO_FATAL_FAILURE(fill(cache, top));
  cache.find(1, kNow + 1min).aggregation.reset();
  const TopCache::Lookup found = cache.find(1, kNow + 1min);
  EXPECT_EQ(found.top, top);
  EXPECT_NE(found.aggregation, nullptr);
}

TEST(TopCache, ClearDropsStoredAndUnfinishedResults) {
  TopCache cache;
  ASSERT_NO_FATAL_FAILURE(fill(cache, make_top(kNow, 1)));
  ASSERT_NO_FATAL_FAILURE(fill(cache, make_top(kNow, 2)));
  TopCache::Lookup unfinished = cache.find(3, kNow);
  cache.clear();
  EXPECT_EQ(cache.find(1, kNow).top, nullptr);
  EXPECT_EQ(cache.find(2, kNow).top, nullptr);

  bool woken = false;
  cache.wait(3, [&woken] { woken = true; });
  unfinished.aggregation->complete(make_top(kNow, 3));
  EXPECT_TRUE(woken);
  const TopCache::Lookup found = cache.find(3, kNow);
  EXPECT_EQ(found.top, nullptr);
  ASSERT_NE(found.aggregation, nullptr);
  // 消したあとに始めた集計は入る
  const std::shared_ptr<const Top> fresh = make_top(kNow, 3);
  found.aggregation->complete(fresh);
  EXPECT_EQ(cache.find(3, kNow).top, fresh);
}

// 役目は 1 つだけ渡り、待った処理は、別のスレッドで失敗しても必ず起きる
TEST(TopCache, GivesOneAggregationToConcurrentThreads) {
  constexpr std::size_t kThreads = 8;
  for (int round = 0; round < 50; ++round) {
    TopCache cache;
    std::vector<AggregationPtr> given(kThreads);
    std::atomic<int> woken = 0;
    std::latch ready(kThreads);
    std::latch looked(kThreads);
    {
      std::vector<std::jthread> threads;
      threads.reserve(kThreads);
      for (std::size_t i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
          ready.arrive_and_wait();
          given.at(i) = cache.find(1, kNow).aggregation;
          looked.arrive_and_wait();
          if (!given.at(i)) {
            cache.wait(1, [&woken] { ++woken; });
            return;
          }
          given.at(i).reset();
          ++woken;
        });
      }
    }
    EXPECT_EQ(woken, static_cast<int>(kThreads));
    EXPECT_NE(cache.find(1, kNow).aggregation, nullptr);
  }
}

}  // namespace
}  // namespace ghost::ranking
