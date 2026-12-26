#include "ghost/sim/injection.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ghost::sim {
namespace {

using namespace std::chrono_literals;
using std::chrono::milliseconds;

constexpr std::string_view kItem = "/items/{id}";
constexpr std::string_view kList = "/items";
constexpr std::string_view kExternal = "external";
constexpr std::string_view kStore = "store";
constexpr std::int64_t kMaxCount = std::numeric_limits<std::int64_t>::max();

// kItem は上限が小さく、件数の分を使えない。kList は使える
const Injection::EndpointSpecs kEndpoints = {
    {std::string(kItem),
     {.defaults = {.min_delay = 5ms, .max_delay = 50ms}, .delay_limit = 200ms}},
    {std::string(kList), {.unit_delay_limit = 500ms}},
};

// kExternal だけが、タイムアウトの時間を持つ
const Injection::TargetSpecs kTargets = {
    {std::string(kExternal),
     {.defaults = {.min_delay = 10ms, .max_delay = 100ms}, .timeout = 3s}},
    {std::string(kStore), {}},
};

// 乱数と組にして、シードごとに新しく作る
struct Fixture {
  explicit Fixture(std::uint64_t seed = Random::kDefaultSeed) : random(seed) {}

  EndpointDecision endpoint(std::string_view name, std::int64_t units = 0) {
    return injection.decide_endpoint(*injection.settings(), name, units);
  }
  CallDecision call(std::string_view name) {
    return injection.decide_call(*injection.settings(), name);
  }

  Random random;
  Injection injection{random, kEndpoints, kTargets};
};

void expect_changed(ChangeResult result) {
  EXPECT_EQ(result, ChangeResult::kChanged);
}

std::vector<CallResult> take_results(Fixture& fixture, std::string_view name,
                                     int count) {
  std::vector<CallResult> results;
  results.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    results.push_back(fixture.call(name).result);
  }
  return results;
}

TEST(InjectionTest, FindsLimitsOfKnownEndpoint) {
  const Fixture fixture;
  const EndpointSpec* const item = fixture.injection.find_endpoint(kItem);
  ASSERT_NE(item, nullptr);
  EXPECT_EQ(item->delay_limit, 200ms);
  EXPECT_FALSE(item->unit_delay_limit);
  EXPECT_EQ(fixture.injection.find_endpoint("/none"), nullptr);
}

TEST(InjectionTest, FindsSpecOfKnownTarget) {
  const Fixture fixture;
  const TargetSpec* const external = fixture.injection.find_target(kExternal);
  ASSERT_NE(external, nullptr);
  EXPECT_EQ(external->timeout, 3s);
  EXPECT_EQ(fixture.injection.find_target(kItem), nullptr);
}

TEST(InjectionTest, EndpointDelayCoversBothEnds) {
  Fixture fixture;
  expect_changed(fixture.injection.change_endpoint(
      kItem, {.min_delay = 3ms, .max_delay = 6ms}));
  std::array<int, 4> counts{};
  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    const auto delay = fixture.endpoint(kItem).delay;
    ASSERT_GE(delay, 3ms);
    ASSERT_LE(delay, 6ms);
    ++counts.at(static_cast<std::size_t>((delay - 3ms).count()));
  }
  for (std::size_t i = 0; i < counts.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_GT(counts.at(i), 0);
  }
}

TEST(InjectionTest, CallDelayCoversBothEnds) {
  Fixture fixture;
  expect_changed(fixture.injection.change_target(
      kStore, {.min_delay = 3ms, .max_delay = 6ms, .error_rate = 0.5}));
  // 失敗でも成功でも、選んだ遅延になる
  std::array<std::array<int, 4>, 2> counts{};
  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    const auto decision = fixture.call(kStore);
    ASSERT_NE(decision.result, CallResult::kTimeout);
    ASSERT_GE(decision.delay, 3ms);
    ASSERT_LE(decision.delay, 6ms);
    ++counts.at(decision.result == CallResult::kError ? 1 : 0)
          .at(static_cast<std::size_t>((decision.delay - 3ms).count()));
  }
  for (std::size_t error = 0; error < counts.size(); ++error) {
    SCOPED_TRACE(error);
    for (std::size_t i = 0; i < counts.at(error).size(); ++i) {
      SCOPED_TRACE(i);
      EXPECT_GT(counts.at(error).at(i), 0);
    }
  }
}

TEST(InjectionTest, ProportionalDelayStopsAtLimit) {
  Fixture fixture;
  expect_changed(
      fixture.injection.change_endpoint(kList, {.delay_per_unit = 3ms}));
  struct Case {
    std::int64_t units;
    milliseconds expected;
  };
  const std::vector<Case> cases = {
      {0, 0ms}, {1, 3ms}, {166, 498ms}, {167, 500ms}, {kMaxCount, 500ms},
  };
  for (const auto& [units, expected] : cases) {
    SCOPED_TRACE(units);
    EXPECT_EQ(fixture.endpoint(kList, units).delay, expected);
  }

  expect_changed(fixture.injection.change_endpoint(
      kList, {.min_delay = 7ms, .max_delay = 7ms}));
  EXPECT_EQ(fixture.endpoint(kList, 2).delay, 13ms);
}

TEST(InjectionTest, TotalDelayStopsAtMaximum) {
  Fixture fixture;
  expect_changed(fixture.injection.change_endpoint(
      kList,
      {.min_delay = 59600ms, .max_delay = 59600ms, .delay_per_unit = 1ms}));
  EXPECT_EQ(fixture.endpoint(kList, 399).delay, 59999ms);
  EXPECT_EQ(fixture.endpoint(kList, 400).delay, 60000ms);
  EXPECT_EQ(fixture.endpoint(kList, 500).delay, 60000ms);
}

TEST(InjectionTest, UnitsAreIgnoredWithoutUnitDelay) {
  Fixture fixture;
  EXPECT_EQ(fixture.endpoint(kList, kMaxCount).delay, 0ms);
  EXPECT_LE(fixture.endpoint(kItem, kMaxCount).delay, 50ms);
}

TEST(InjectionTest, RatesOfZeroAndOneAreCertain) {
  Fixture fixture;
  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    ASSERT_FALSE(fixture.endpoint(kItem).reset);
    ASSERT_EQ(fixture.call(kExternal).result, CallResult::kSuccess);
  }

  expect_changed(fixture.injection.change_endpoint(kItem, {.reset_rate = 1.0}));
  expect_changed(
      fixture.injection.change_target(kExternal, {.error_rate = 1.0}));
  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    ASSERT_TRUE(fixture.endpoint(kItem).reset);
    ASSERT_EQ(fixture.call(kExternal).result, CallResult::kError);
  }

  expect_changed(fixture.injection.change_target(
      kExternal, {.error_rate = 0.0, .timeout_rate = 1.0}));
  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    ASSERT_EQ(fixture.call(kExternal).result, CallResult::kTimeout);
  }
}

TEST(InjectionTest, OneDrawIsSplitBetweenErrorAndTimeout) {
  Fixture fixture;
  expect_changed(fixture.injection.change_target(
      kExternal, {.error_rate = 0.3, .timeout_rate = 0.2}));
  Random reference;
  std::array<int, 3> counts{};
  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    const double drawn = reference.fraction("call_result:external");
    const auto expected = drawn < 0.3   ? CallResult::kError
                          : drawn < 0.5 ? CallResult::kTimeout
                                        : CallResult::kSuccess;
    const auto decision = fixture.call(kExternal);
    ASSERT_EQ(decision.result, expected);
    if (expected == CallResult::kTimeout) {
      ASSERT_EQ(decision.delay, 3s);
    }
    if (expected != CallResult::kTimeout) {
      ASSERT_LE(decision.delay, 100ms);
    }
    ++counts.at(static_cast<std::size_t>(expected));
  }
  EXPECT_TRUE(std::ranges::all_of(counts, [](int n) { return n > 0; }));
}

TEST(InjectionTest, SumOfRatesIsLimitedToOne) {
  Fixture fixture;
  auto& injection = fixture.injection;
  // 10 進で足して 1 になる組は、すべて受け付ける
  for (int i = 0; i <= 1000; ++i) {
    SCOPED_TRACE(i);
    ASSERT_EQ(injection.change_target(kExternal,
                                      {.error_rate = i / 1000.0,
                                       .timeout_rate = (1000 - i) / 1000.0}),
              ChangeResult::kChanged);
  }

  expect_changed(injection.change_target(
      kExternal, {.error_rate = 0.9, .timeout_rate = 0.1}));
  for (int i = 0; i < 1000; ++i) {
    SCOPED_TRACE(i);
    ASSERT_NE(fixture.call(kExternal).result, CallResult::kSuccess);
  }

  EXPECT_EQ(injection.change_target(kExternal, {.timeout_rate = 0.100001}),
            ChangeResult::kInvalidValue);
  // 変えない方の今の値とも合計する
  EXPECT_EQ(injection.change_target(kExternal, {.error_rate = 1.0}),
            ChangeResult::kInvalidValue);
}

TEST(InjectionTest, FailNextFailsExactlyNextCalls) {
  Fixture fixture;
  expect_changed(fixture.injection.change_target(kExternal, {.fail_next = 3}));
  const auto error = CallResult::kError;
  const auto success = CallResult::kSuccess;

  EXPECT_EQ(take_results(fixture, kStore, 2), (std::vector{success, success}));
  EXPECT_EQ(take_results(fixture, kExternal, 5),
            (std::vector{error, error, error, success, success}));

  // 残りに足さず、置き換える
  expect_changed(fixture.injection.change_target(kExternal, {.fail_next = 3}));
  expect_changed(fixture.injection.change_target(kExternal, {.fail_next = 1}));
  EXPECT_EQ(take_results(fixture, kExternal, 2), (std::vector{error, success}));
  expect_changed(fixture.injection.change_target(kExternal, {.fail_next = 3}));
  expect_changed(fixture.injection.change_target(kExternal, {.fail_next = 0}));
  EXPECT_EQ(fixture.call(kExternal).result, success);
}

TEST(InjectionTest, ReportsRemainingFailNext) {
  Fixture fixture;
  auto& injection = fixture.injection;
  expect_changed(injection.change_target(kExternal, {.fail_next = 2}));
  EXPECT_EQ(injection.fail_next(kExternal), 2);
  EXPECT_EQ(injection.fail_next(kStore), 0);
  static_cast<void>(fixture.call(kExternal));
  EXPECT_EQ(injection.fail_next(kExternal), 1);
  static_cast<void>(take_results(fixture, kExternal, 2));
  EXPECT_EQ(injection.fail_next(kExternal), 0);
  EXPECT_THROW(static_cast<void>(injection.fail_next(kItem)),
               std::invalid_argument);
}

TEST(InjectionTest, FailNextTakesPriorityOverRates) {
  Fixture fixture;
  expect_changed(fixture.injection.change_target(
      kExternal, {.timeout_rate = 1.0, .fail_next = 2}));
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    const auto decision = fixture.call(kExternal);
    EXPECT_EQ(decision.result, CallResult::kError);
    EXPECT_GE(decision.delay, 10ms);
    EXPECT_LE(decision.delay, 100ms);
  }
  EXPECT_EQ(fixture.call(kExternal).result, CallResult::kTimeout);
}

TEST(InjectionTest, FailNextIsSharedWithOlderSettings) {
  Fixture fixture;
  const auto older = fixture.injection.settings();
  expect_changed(fixture.injection.change_target(kExternal, {.fail_next = 1}));
  EXPECT_EQ(fixture.injection.decide_call(*older, kExternal).result,
            CallResult::kError);
  EXPECT_EQ(fixture.call(kExternal).result, CallResult::kSuccess);
}

TEST(InjectionTest, ConcurrentCallsShareFailNext) {
  constexpr int kThreads = 8;
  constexpr int kCalls = 1000;
  for (const int fail_next : {3, 4000}) {
    SCOPED_TRACE(fail_next);
    Fixture fixture;
    expect_changed(
        fixture.injection.change_target(kExternal, {.fail_next = fail_next}));
    std::latch start(kThreads);
    std::vector<std::vector<CallResult>> results(kThreads);
    {
      std::vector<std::jthread> threads;
      threads.reserve(kThreads);
      for (auto& result : results) {
        threads.emplace_back([&fixture, &start, &result] {
          start.arrive_and_wait();
          result = take_results(fixture, kExternal, kCalls);
        });
      }
    }
    std::ptrdiff_t errors = 0;
    std::ptrdiff_t successes = 0;
    for (const auto& result : results) {
      errors += std::ranges::count(result, CallResult::kError);
      successes += std::ranges::count(result, CallResult::kSuccess);
    }
    EXPECT_EQ(errors, fail_next);
    EXPECT_EQ(successes, kThreads * kCalls - fail_next);
  }
}

TEST(InjectionTest, SelectedDelayReachingTimeoutBecomesTimeout) {
  struct Case {
    milliseconds selected;
    CallResult expected;
    milliseconds delay;
  };
  const std::vector<Case> cases = {
      {2999ms, CallResult::kError, 2999ms},
      {3000ms, CallResult::kTimeout, 3000ms},
      {60000ms, CallResult::kTimeout, 3000ms},
  };
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.selected.count());
    Fixture fixture;
    auto& injection = fixture.injection;
    expect_changed(
        injection.change_target(kExternal, {.min_delay = test_case.selected,
                                            .max_delay = test_case.selected,
                                            .fail_next = 2}));
    const auto decision = fixture.call(kExternal);
    EXPECT_EQ(decision.result, test_case.expected);
    EXPECT_EQ(decision.delay, test_case.delay);

    // 上の 1 回で減ったので、残りは 1 回
    expect_changed(injection.change_target(
        kExternal, {.min_delay = 0ms, .max_delay = 0ms}));
    EXPECT_EQ(take_results(fixture, kExternal, 2),
              (std::vector{CallResult::kError, CallResult::kSuccess}));
  }
}

TEST(InjectionTest, LongDelayDoesNotTimeOutWithoutTimeout) {
  Fixture fixture;
  expect_changed(fixture.injection.change_target(
      kStore, {.min_delay = 60000ms, .max_delay = 60000ms}));
  const auto decision = fixture.call(kStore);
  EXPECT_EQ(decision.result, CallResult::kSuccess);
  EXPECT_EQ(decision.delay, 60000ms);
}

TEST(InjectionTest, SameSeedGivesSameFailures) {
  const auto take = [](std::uint64_t seed) {
    Fixture fixture(seed);
    expect_changed(
        fixture.injection.change_target(kExternal, {.error_rate = 0.3}));
    return take_results(fixture, kExternal, 200);
  };
  const auto results = take(42);
  EXPECT_EQ(take(42), results);
  EXPECT_NE(take(43), results);
  EXPECT_GT(std::ranges::count(results, CallResult::kError), 0);
}

// 途中で設定を変えても、乱数の列が、1 件につき 1 つずつ進む
TEST(InjectionTest, ChangesDoNotShiftStreams) {
  Fixture fixture;
  auto& injection = fixture.injection;
  Random reference;
  // 途中で変えない方も、列がずれると結果に出る設定にする
  expect_changed(injection.change_target(
      kStore, {.min_delay = 0ms, .max_delay = 999ms, .error_rate = 0.5}));
  expect_changed(injection.change_endpoint(kItem, {.reset_rate = 0.5}));
  const std::vector<TargetChange> target_changes = {
      {.error_rate = 0.0, .timeout_rate = 0.0},
      {.error_rate = 1.0},
      {.error_rate = 0.0, .timeout_rate = 1.0},
      {.timeout_rate = 0.0, .fail_next = 5},
      {.min_delay = 5000ms, .max_delay = 5000ms},
      {.min_delay = 0ms, .max_delay = 0ms},
  };
  const std::vector<EndpointChange> endpoint_changes = {
      {.reset_rate = 0.0},
      {.reset_rate = 1.0},
      {.min_delay = 0ms, .max_delay = 0ms},
      {.delay_per_unit = 7ms},
  };

  for (int round = 0; round < 50; ++round) {
    SCOPED_TRACE(round);
    const auto index = static_cast<std::size_t>(round);
    // 変えた設定で 3 件ずつ決め、参照の列も同じ数だけ進める
    expect_changed(injection.change_target(
        kExternal, target_changes.at(index % target_changes.size())));
    expect_changed(injection.change_endpoint(
        kList, endpoint_changes.at(index % endpoint_changes.size())));
    for (int i = 0; i < 3; ++i) {
      static_cast<void>(fixture.call(kExternal));
      static_cast<void>(fixture.endpoint(kList, i));
      for (const auto* name : {"call_latency:external", "call_result:external",
                               "latency:/items", "reset:/items"}) {
        static_cast<void>(reference.fraction(name));
      }
    }

    // 決まった設定に戻すと、参照の列の続きと同じ結果になる
    expect_changed(injection.change_target(kExternal, {.min_delay = 0ms,
                                                       .max_delay = 999ms,
                                                       .error_rate = 0.5,
                                                       .timeout_rate = 0.0,
                                                       .fail_next = 0}));
    expect_changed(injection.change_endpoint(kList, {.min_delay = 0ms,
                                                     .max_delay = 999ms,
                                                     .delay_per_unit = 0ms,
                                                     .reset_rate = 0.5}));
    const auto call = fixture.call(kExternal);
    ASSERT_EQ(call.delay.count(),
              reference.uniform("call_latency:external", 0, 999));
    ASSERT_EQ(call.result == CallResult::kError,
              reference.chance("call_result:external", 0.5));
    const auto endpoint = fixture.endpoint(kList);
    ASSERT_EQ(endpoint.delay.count(),
              reference.uniform("latency:/items", 0, 999));
    ASSERT_EQ(endpoint.reset, reference.chance("reset:/items", 0.5));

    // ほかのエンドポイントと呼び出し先は、影響を受けない
    const auto other_call = fixture.call(kStore);
    ASSERT_EQ(other_call.delay.count(),
              reference.uniform("call_latency:store", 0, 999));
    ASSERT_EQ(other_call.result == CallResult::kError,
              reference.chance("call_result:store", 0.5));
    const auto other_endpoint = fixture.endpoint(kItem);
    ASSERT_EQ(other_endpoint.delay.count(),
              reference.uniform("latency:/items/{id}", 5, 50));
    ASSERT_EQ(other_endpoint.reset, reference.chance("reset:/items/{id}", 0.5));
  }
}

TEST(InjectionTest, OmittedItemsAreNotChanged) {
  Fixture fixture;
  auto& injection = fixture.injection;
  expect_changed(injection.change_endpoint(kList, {.min_delay = 1ms,
                                                   .max_delay = 9ms,
                                                   .delay_per_unit = 2ms,
                                                   .reset_rate = 0.25}));
  expect_changed(injection.change_endpoint(kList, {.max_delay = 8ms}));
  expect_changed(injection.change_endpoint(kList, {}));
  const auto endpoint = injection.settings()->endpoints.at(std::string(kList));
  EXPECT_EQ(endpoint.min_delay, 1ms);
  EXPECT_EQ(endpoint.max_delay, 8ms);
  EXPECT_EQ(endpoint.delay_per_unit, 2ms);
  EXPECT_EQ(endpoint.reset_rate, 0.25);

  expect_changed(injection.change_target(
      kExternal, {.error_rate = 0.5, .timeout_rate = 0.25, .fail_next = 1}));
  expect_changed(injection.change_target(kExternal, {.min_delay = 20ms}));
  const auto target = injection.settings()->targets.at(std::string(kExternal));
  EXPECT_EQ(target.min_delay, 20ms);
  EXPECT_EQ(target.max_delay, 100ms);
  EXPECT_EQ(target.error_rate, 0.5);
  EXPECT_EQ(target.timeout_rate, 0.25);
  expect_changed(injection.change_target(
      kExternal, {.error_rate = 0.0, .timeout_rate = 0.0}));
  EXPECT_EQ(take_results(fixture, kExternal, 2),
            (std::vector{CallResult::kError, CallResult::kSuccess}));
}

TEST(InjectionTest, InvalidEndpointChangeChangesNothing) {
  constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  Fixture fixture;
  auto& injection = fixture.injection;
  const auto before = injection.settings();
  struct Case {
    std::string_view name;
    EndpointChange change;
  };
  // どれも、正しい項目を一緒に渡す
  const std::vector<Case> cases = {
      {kItem, {.min_delay = -1ms, .reset_rate = 0.5}},
      {kItem, {.min_delay = 51ms, .reset_rate = 0.5}},
      {kItem, {.max_delay = 4ms, .reset_rate = 0.5}},
      {kItem, {.max_delay = 201ms, .reset_rate = 0.5}},
      {kItem, {.max_delay = milliseconds{kMaxCount}, .reset_rate = 0.5}},
      {kItem, {.delay_per_unit = 0ms, .reset_rate = 0.5}},
      {kList, {.max_delay = 60001ms, .reset_rate = 0.5}},
      {kList, {.delay_per_unit = -1ms, .reset_rate = 0.5}},
      {kList, {.delay_per_unit = 1001ms, .reset_rate = 0.5}},
      {kItem, {.min_delay = 6ms, .reset_rate = -0.1}},
      {kItem, {.min_delay = 6ms, .reset_rate = 1.1}},
      {kItem, {.min_delay = 6ms, .reset_rate = kNan}},
      {kItem, {.min_delay = 6ms, .reset_rate = kInfinity}},
      {kItem, {.min_delay = 6ms, .reset_rate = -kInfinity}},
  };
  for (std::size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(injection.change_endpoint(cases[i].name, cases[i].change),
              ChangeResult::kInvalidValue);
    // 塊は変更のたびに差し替わるので、同じ塊なら何も変わっていない
    EXPECT_EQ(injection.settings(), before);
  }
  EXPECT_EQ(injection.change_endpoint("/unknown", {}),
            ChangeResult::kUnknownName);
  EXPECT_EQ(injection.change_endpoint(kExternal, {}),
            ChangeResult::kUnknownName);
  EXPECT_EQ(injection.settings(), before);

  expect_changed(injection.change_endpoint(kItem, {.max_delay = 200ms}));
  expect_changed(injection.change_endpoint(
      kList, {.max_delay = 60000ms, .delay_per_unit = 1000ms}));
}

TEST(InjectionTest, InvalidTargetChangeChangesNothing) {
  constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  Fixture fixture;
  auto& injection = fixture.injection;
  expect_changed(injection.change_target(kExternal, {.fail_next = 1}));
  expect_changed(injection.change_target(kStore, {.fail_next = 1}));
  const auto before = injection.settings();
  struct Case {
    std::string_view name;
    TargetChange change;
  };
  // fail_next だけが先に変わらないことも確かめる
  const std::vector<Case> cases = {
      {kExternal, {.min_delay = -1ms, .fail_next = 9}},
      {kExternal, {.min_delay = 101ms, .fail_next = 9}},
      {kExternal, {.max_delay = 60001ms, .fail_next = 9}},
      {kExternal, {.error_rate = -0.1, .fail_next = 9}},
      {kExternal, {.error_rate = 1.1, .fail_next = 9}},
      {kExternal, {.error_rate = kNan, .fail_next = 9}},
      {kExternal, {.error_rate = kInfinity, .fail_next = 9}},
      {kExternal, {.timeout_rate = -0.1, .fail_next = 9}},
      {kExternal, {.timeout_rate = kNan, .fail_next = 9}},
      {kExternal, {.timeout_rate = -kInfinity, .fail_next = 9}},
      {kExternal, {.error_rate = 1.1, .timeout_rate = -0.1, .fail_next = 9}},
      {kExternal, {.error_rate = 0.5, .timeout_rate = 0.6, .fail_next = 9}},
      {kExternal, {.error_rate = 0.5, .fail_next = -1}},
      {kStore, {.timeout_rate = 0.0, .fail_next = 9}},
      {kStore, {.timeout_rate = 0.5, .fail_next = 9}},
  };
  for (std::size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(injection.change_target(cases[i].name, cases[i].change),
              ChangeResult::kInvalidValue);
    EXPECT_EQ(injection.settings(), before);
  }
  EXPECT_EQ(injection.change_target("unknown", {}), ChangeResult::kUnknownName);
  EXPECT_EQ(injection.settings(), before);
  for (const auto name : {kExternal, kStore}) {
    SCOPED_TRACE(name);
    EXPECT_EQ(take_results(fixture, name, 2),
              (std::vector{CallResult::kError, CallResult::kSuccess}));
  }
}

TEST(InjectionTest, RestoresEndpointsAndTargetsSeparately) {
  Fixture fixture;
  auto& injection = fixture.injection;
  const auto change_all = [&injection] {
    expect_changed(injection.change_endpoint(
        kItem, {.max_delay = 60ms, .reset_rate = 0.5}));
    expect_changed(injection.change_endpoint(kList, {.delay_per_unit = 9ms}));
    expect_changed(injection.change_target(
        kExternal, {.max_delay = 200ms, .error_rate = 0.5, .fail_next = 5}));
    expect_changed(injection.change_target(kStore, {.max_delay = 1ms}));
  };
  const auto expect_state = [&injection](bool endpoints, bool targets) {
    const auto now = injection.settings();
    const auto& item = now->endpoints.at(std::string(kItem));
    const auto& list = now->endpoints.at(std::string(kList));
    const auto& external = now->targets.at(std::string(kExternal));
    const auto& store = now->targets.at(std::string(kStore));
    EXPECT_EQ(item.min_delay, 5ms);
    EXPECT_EQ(item.max_delay, endpoints ? 60ms : 50ms);
    EXPECT_EQ(item.reset_rate, endpoints ? 0.5 : 0.0);
    EXPECT_EQ(list.delay_per_unit, endpoints ? 9ms : 0ms);
    EXPECT_EQ(external.min_delay, 10ms);
    EXPECT_EQ(external.max_delay, targets ? 200ms : 100ms);
    EXPECT_EQ(external.error_rate, targets ? 0.5 : 0.0);
    EXPECT_EQ(store.max_delay, targets ? 1ms : 0ms);
  };

  change_all();
  injection.restore_endpoints();
  expect_state(false, true);
  EXPECT_EQ(take_results(fixture, kExternal, 3),
            std::vector(3, CallResult::kError));

  change_all();
  injection.restore_targets();
  expect_state(true, false);
  EXPECT_EQ(fixture.call(kExternal).result, CallResult::kSuccess);
}

TEST(InjectionTest, ReceivedSettingsDoNotChange) {
  Fixture fixture;
  auto& injection = fixture.injection;
  const auto older = injection.settings();
  expect_changed(injection.change_endpoint(
      kItem, {.min_delay = 200ms, .max_delay = 200ms, .reset_rate = 1.0}));
  expect_changed(injection.change_target(kExternal, {.error_rate = 1.0}));

  const auto endpoint = injection.decide_endpoint(*older, kItem, 0);
  EXPECT_LE(endpoint.delay, 50ms);
  EXPECT_FALSE(endpoint.reset);
  EXPECT_EQ(injection.decide_call(*older, kExternal).result,
            CallResult::kSuccess);
  EXPECT_EQ(fixture.endpoint(kItem).delay, 200ms);
}

TEST(InjectionTest, ChangesWhileDecidingAreNotMixed) {
  constexpr int kDeciders = 4;
  constexpr int kDecisions = 1000;
  Fixture fixture;
  auto& injection = fixture.injection;
  // 遅延と切断が、必ずこの 2 組のどちらかになる
  const EndpointChange keep{
      .min_delay = 10ms, .max_delay = 10ms, .reset_rate = 0.0};
  const EndpointChange close{
      .min_delay = 20ms, .max_delay = 20ms, .reset_rate = 1.0};
  expect_changed(injection.change_endpoint(kItem, keep));

  std::latch start(kDeciders + 2);
  std::latch decided(kDeciders);
  std::vector<int> mixed(kDeciders, 0);
  std::atomic<int> rejected = 0;
  {
    std::vector<std::jthread> threads;
    threads.reserve(kDeciders + 2);
    for (int& count : mixed) {
      threads.emplace_back([&fixture, &start, &decided, &count] {
        start.arrive_and_wait();
        for (int i = 0; i < kDecisions; ++i) {
          const auto decision = fixture.endpoint(kItem);
          if (decision.delay != (decision.reset ? 20ms : 10ms)) {
            ++count;
          }
          static_cast<void>(fixture.call(kExternal));
        }
        decided.count_down();
      });
    }
    threads.emplace_back([&] {
      start.arrive_and_wait();
      do {
        for (const auto& change : {close, keep}) {
          if (injection.change_endpoint(kItem, change) !=
              ChangeResult::kChanged) {
            ++rejected;
          }
        }
      } while (!decided.try_wait());
    });
    // 別の項目を同時に変えても、片方の変更が消えない
    threads.emplace_back([&] {
      start.arrive_and_wait();
      std::int64_t delay = 0;
      do {
        delay = (delay + 1) % 1000;
        if (injection.change_endpoint(kList,
                                      {.max_delay = milliseconds{delay}}) !=
                ChangeResult::kChanged ||
            injection.settings()
                    ->endpoints.at(std::string(kList))
                    .max_delay.count() != delay) {
          ++rejected;
        }
        static_cast<void>(
            injection.change_target(kExternal, {.fail_next = delay}));
      } while (!decided.try_wait());
    });
  }
  EXPECT_EQ(mixed, std::vector<int>(kDeciders, 0));
  EXPECT_EQ(rejected, 0);
}

TEST(InjectionTest, DecidingWithUnknownNameOrNegativeUnitsThrows) {
  Fixture fixture;
  EXPECT_THROW(static_cast<void>(fixture.endpoint("/unknown")),
               std::invalid_argument);
  EXPECT_THROW(static_cast<void>(fixture.call("unknown")),
               std::invalid_argument);
  EXPECT_THROW(static_cast<void>(fixture.endpoint(kList, -1)),
               std::invalid_argument);
}

TEST(InjectionTest, RejectsInvalidSpecs) {
  const std::vector<EndpointSpec> endpoints = {
      {.defaults = {.min_delay = 2ms, .max_delay = 1ms}},
      {.defaults = {.max_delay = 11ms}, .delay_limit = 10ms},
      {.defaults = {.delay_per_unit = 1ms}},
      {.delay_limit = 60001ms},
      {.delay_limit = -1ms},
      {.unit_delay_limit = 60001ms},
      {.unit_delay_limit = -1ms},
  };
  Random random;
  for (std::size_t i = 0; i < endpoints.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_THROW(Injection(random, {{"/items", endpoints[i]}}, {}),
                 std::invalid_argument);
  }
  const std::vector<TargetSpec> targets = {
      {.defaults = {.error_rate = 1.1}},
      {.defaults = {.timeout_rate = 0.1}},
      {.timeout = 0ms},
      {.timeout = -1ms},
  };
  for (std::size_t i = 0; i < targets.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_THROW(Injection(random, {}, {{"external", targets[i]}}),
                 std::invalid_argument);
  }
}

}  // namespace
}  // namespace ghost::sim
