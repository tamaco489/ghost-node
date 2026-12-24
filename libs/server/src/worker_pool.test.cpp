#include "worker_pool.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <latch>
#include <memory>
#include <stdexcept>

#include "test_gate.hpp"

namespace ghost::server {
namespace {

TEST(WorkerPool, RunsJobsOnAllThreadsAtOnce) {
  constexpr int kThreads = 4;
  std::latch all_running(kThreads);
  std::latch done(kThreads);
  WorkerPool pool({.threads = kThreads, .max_queue = kThreads});
  for (int i = 0; i < kThreads; ++i) {
    ASSERT_TRUE(pool.try_submit([&] {
      // 同時に動かなければ、ここで止まる
      all_running.arrive_and_wait();
      done.count_down();
    }));
  }
  done.wait();
}

TEST(WorkerPool, RejectsJobWhenQueueIsFull) {
  Gate gate;
  std::latch queued_ran(2);
  WorkerPool pool({.threads = 1, .max_queue = 2});
  const GateOpener opener(gate);
  ASSERT_TRUE(pool.try_submit([&gate] { gate.pass(); }));
  ASSERT_TRUE(gate.wait_entered());

  // 動いている処理は、キューの数に入らない
  EXPECT_TRUE(pool.try_submit([&] { queued_ran.count_down(); }));
  EXPECT_TRUE(pool.try_submit([&] { queued_ran.count_down(); }));
  EXPECT_FALSE(pool.try_submit([] {}));

  gate.open();
  queued_ran.wait();
}

TEST(WorkerPool, StopDiscardsQueuedJobsAndKeepsRunningOne) {
  Gate gate;
  std::atomic<bool> queued_ran = false;
  const auto held = std::make_shared<int>(0);
  {
    WorkerPool pool({.threads = 1, .max_queue = 1});
    const GateOpener opener(gate);
    EXPECT_FALSE(pool.has_running_job());
    ASSERT_TRUE(pool.try_submit([&gate] { gate.pass(); }));
    ASSERT_TRUE(gate.wait_entered());
    ASSERT_TRUE(pool.try_submit([&queued_ran, held] { queued_ran = true; }));

    pool.request_stop();
    EXPECT_TRUE(pool.has_running_job());
    EXPECT_EQ(held.use_count(), 1) << "捨てた処理が残っている";
    EXPECT_FALSE(pool.try_submit([] {}));
    gate.open();
  }
  EXPECT_FALSE(queued_ran);
}

TEST(WorkerPool, RejectsZeroOptions) {
  EXPECT_THROW(WorkerPool({.threads = 0, .max_queue = 1}),
               std::invalid_argument);
  EXPECT_THROW(WorkerPool({.threads = 1, .max_queue = 0}),
               std::invalid_argument);
}

}  // namespace
}  // namespace ghost::server
