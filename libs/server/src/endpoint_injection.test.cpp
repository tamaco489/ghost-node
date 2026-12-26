#include "ghost/server/endpoint_injection.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ghost/server/handler.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

const std::string kEndpoint = "GET /items/{id}";
const std::string kExternal = "external";

// 同じシードと設定で 2 つ作り、片方で、選ばれるはずの値を調べる。
struct Source {
  Source()
      : injection(random,
                  {{kEndpoint,
                    {.defaults = {.min_delay = milliseconds{0},
                                  .max_delay = milliseconds{1000},
                                  .delay_per_unit = milliseconds{1000},
                                  .reset_rate = 0.5},
                     .unit_delay_limit = sim::kMaxDelay}}},
                  {{std::string(kDatabaseTarget),
                    {.defaults = {.max_delay = milliseconds{1000},
                                  .error_rate = 0.5}}},
                   {kExternal,
                    {.defaults = {.max_delay = milliseconds{1000},
                                  .error_rate = 0.3,
                                  .timeout_rate = 0.3},
                     .timeout = milliseconds{2000}}}}) {}

  sim::EndpointDecision next(std::int64_t units = 0) {
    return injection.decide_endpoint(*injection.settings(), kEndpoint, units);
  }

  sim::CallDecision next_database() {
    return injection.decide_call(*injection.settings(), kDatabaseTarget);
  }

  sim::CallDecision next_external() {
    return injection.decide_call(*injection.settings(), kExternal);
  }

  sim::Random random{1};
  sim::Injection injection;
};

constexpr int kRequests = 50;

// DB の失敗を引いたか。
bool has_database_error(const EndpointInjection& request) {
  return std::ranges::any_of(request.failed_calls(),
                             [](const FailedCall& failed) {
                               return failed.target == kDatabaseTarget &&
                                      failed.result == sim::CallResult::kError;
                             });
}

TEST(EndpointInjection, DrawsOncePerRequestWhetherDelayIsTakenOrNot) {
  Source source;
  Source expected;
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    EndpointInjection request(source.injection, kEndpoint);
    const int units = i % 3;
    const auto decision = expected.next(units);
    if (i % 2 == 0) {
      EXPECT_EQ(request.take_delay(units), decision.delay);
    }
    EXPECT_EQ(request.is_reset(), decision.reset);
    EXPECT_EQ(request.is_reset(), decision.reset);
  }
}

TEST(EndpointInjection, DoesNotDrawAgainWhenDelayIsMisused) {
  Source source;
  Source expected;
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    EndpointInjection request(source.injection, kEndpoint);
    const auto decision = expected.next();
    EXPECT_THROW(static_cast<void>(request.take_delay(-1)),
                 std::invalid_argument);
    EXPECT_EQ(request.take_delay(0), decision.delay);
    EXPECT_THROW(static_cast<void>(request.take_delay(0)), std::logic_error);
    EXPECT_EQ(request.is_reset(), decision.reset);
  }
}

TEST(EndpointInjection, DrawsDatabaseFaultOnlyWhenTaken) {
  Source source;
  Source expected;
  int errors = 0;
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    EndpointInjection request(source.injection, kEndpoint);
    EXPECT_FALSE(has_database_error(request));
    if (i % 2 == 0) {
      const auto decision = expected.next_database();
      const auto taken = request.take_call(kDatabaseTarget);
      EXPECT_EQ(taken.delay, decision.delay);
      EXPECT_EQ(taken.result, decision.result);
      // 2 回目は引かず、覚えた結果も変えない
      EXPECT_THROW(static_cast<void>(request.take_call(kDatabaseTarget)),
                   std::logic_error);
      const bool failed = decision.result == sim::CallResult::kError;
      EXPECT_EQ(has_database_error(request), failed);
      errors += failed ? 1 : 0;
    }
    // エンドポイントの切断とは、別に引く
    EXPECT_EQ(request.is_reset(), expected.next().reset);
  }
  EXPECT_GT(errors, 0);
  EXPECT_LT(errors, kRequests / 2);
}

TEST(EndpointInjection, DrawsEachTargetOnceAndRemembersFailures) {
  Source source;
  Source expected;
  std::vector<FailedCall> failures;
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    EndpointInjection request(source.injection, kEndpoint);
    const auto external = expected.next_external();
    const auto taken = request.take_call(kExternal);
    EXPECT_EQ(taken.delay, external.delay);
    EXPECT_EQ(taken.result, external.result);
    EXPECT_THROW(static_cast<void>(request.take_call(kExternal)),
                 std::logic_error);
    // 別の呼び出し先は、別に引ける
    const auto database = expected.next_database();
    EXPECT_EQ(request.take_call(kDatabaseTarget).result, database.result);
    EXPECT_THROW(static_cast<void>(request.take_call(kDatabaseTarget)),
                 std::logic_error);

    std::vector<FailedCall> expected_failures;
    for (const auto& [target, decision] :
         {std::pair{kExternal, external},
          std::pair{std::string(kDatabaseTarget), database}}) {
      if (decision.result != sim::CallResult::kSuccess) {
        expected_failures.push_back({target, decision.result});
      }
    }
    EXPECT_EQ(request.failed_calls(), expected_failures);
    EXPECT_EQ(has_database_error(request),
              database.result == sim::CallResult::kError);
    failures.insert(failures.end(), expected_failures.begin(),
                    expected_failures.end());
  }
  // 失敗とタイムアウトの両方を見ている
  EXPECT_TRUE(std::ranges::any_of(failures, [](const FailedCall& failed) {
    return failed.result == sim::CallResult::kTimeout;
  }));
  EXPECT_TRUE(std::ranges::any_of(failures, [](const FailedCall& failed) {
    return failed.target == kExternal &&
           failed.result == sim::CallResult::kError;
  }));
}

TEST(EndpointInjection, RejectsUnknownTargetWithoutRemembering) {
  Source source;
  EndpointInjection request(source.injection, kEndpoint);
  EXPECT_THROW(static_cast<void>(request.take_call("unknown")),
               std::invalid_argument);
  EXPECT_THROW(static_cast<void>(request.take_call("unknown")),
               std::invalid_argument);
  EXPECT_TRUE(request.failed_calls().empty());
}

TEST(EndpointInjection, ReturnsSuccessWithoutInjection) {
  const Exchange exchange;
  for (int i = 0; i < 2; ++i) {
    const auto decision = exchange.take_call(kExternal);
    EXPECT_EQ(decision.result, sim::CallResult::kSuccess);
    EXPECT_EQ(decision.delay, milliseconds::zero());
  }
}

TEST(EndpointInjection, KeepsSettingsReceivedAtStart) {
  Source source;
  EndpointInjection before(source.injection, kEndpoint);
  ASSERT_EQ(source.injection.change_endpoint(kEndpoint,
                                             {.min_delay = milliseconds{5000},
                                              .max_delay = milliseconds{5000},
                                              .reset_rate = 1.0}),
            sim::ChangeResult::kChanged);
  ASSERT_EQ(source.injection.change_target(kDatabaseTarget,
                                           {.min_delay = milliseconds{5000},
                                            .max_delay = milliseconds{5000}}),
            sim::ChangeResult::kChanged);
  EndpointInjection after(source.injection, kEndpoint);
  EXPECT_LE(before.take_call(kDatabaseTarget).delay, milliseconds{1000});
  EXPECT_EQ(after.take_call(kDatabaseTarget).delay, milliseconds{5000});
  EXPECT_LE(before.take_delay(0), milliseconds{1000});
  EXPECT_EQ(after.take_delay(0), milliseconds{5000});
  EXPECT_TRUE(after.is_reset());
}

}  // namespace
}  // namespace ghost::server
