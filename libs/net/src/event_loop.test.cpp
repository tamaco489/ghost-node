#include "ghost/net/event_loop.hpp"

#include <gtest/gtest.h>
#include <sys/resource.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <latch>
#include <thread>
#include <utility>
#include <vector>

namespace ghost::net {
namespace {

using std::chrono::milliseconds;

TEST(EventLoopTest, RunsPostedTaskOnLoopThread) {
  EventLoop loop;
  std::thread::id loop_thread;
  std::thread::id task_thread;
  std::jthread runner([&] {
    loop_thread = std::this_thread::get_id();
    loop.run();
  });

  loop.post([&] {
    task_thread = std::this_thread::get_id();
    loop.stop();
  });
  runner.join();

  EXPECT_EQ(task_thread, loop_thread);
  EXPECT_NE(task_thread, std::this_thread::get_id());
}

TEST(EventLoopTest, RunsEveryTaskPostedFromManyThreadsInOrder) {
  constexpr int kThreads = 4;
  constexpr int kTasks = 500;
  EventLoop loop;
  std::vector<std::pair<int, int>> ran;
  std::latch start(kThreads);
  std::jthread runner([&] { loop.run(); });

  {
    std::vector<std::jthread> threads;
    threads.reserve(kThreads);
    for (int thread = 0; thread < kThreads; ++thread) {
      threads.emplace_back([&, thread] {
        start.arrive_and_wait();
        for (int i = 0; i < kTasks; ++i) {
          loop.post([&ran, thread, i] { ran.emplace_back(thread, i); });
        }
      });
    }
  }
  loop.stop();
  runner.join();

  ASSERT_EQ(ran.size(), static_cast<std::size_t>(kThreads) * kTasks);
  std::vector<int> next(kThreads, 0);
  for (const auto& [thread, i] : ran) {
    SCOPED_TRACE(thread);
    EXPECT_EQ(i, next.at(static_cast<std::size_t>(thread))++);
  }
}

TEST(EventLoopTest, StopBeforeRunMakesRunReturn) {
  EventLoop loop;
  bool ran = false;
  loop.post([&] { ran = true; });
  loop.stop();

  loop.run();

  EXPECT_TRUE(ran);
}

TEST(EventLoopTest, CanRunAgainAfterStop) {
  EventLoop loop;
  loop.stop();
  loop.run();

  bool ran = false;
  loop.add_timer(milliseconds{1}, [&] {
    ran = true;
    loop.stop();
  });
  loop.run();

  EXPECT_TRUE(ran);
}

TEST(EventLoopTest, RunsTimersInDeadlineOrderAndNotEarly) {
  EventLoop loop;
  std::vector<int> order;
  const EventLoop::Clock::time_point start = EventLoop::Clock::now();
  EventLoop::Clock::duration elapsed{};
  loop.add_timer(milliseconds{30}, [&] {
    order.push_back(30);
    elapsed = EventLoop::Clock::now() - start;
    loop.stop();
  });
  // あとから足した、より早いタイマーが先に動く
  loop.add_timer(milliseconds{10}, [&] { order.push_back(10); });
  loop.add_timer(milliseconds{0}, [&] { order.push_back(0); });
  loop.add_timer(milliseconds{-5}, [&] { order.push_back(-5); });

  loop.run();

  ASSERT_EQ(order.size(), 4U);
  EXPECT_EQ(order.at(2), 10);
  EXPECT_EQ(order.at(3), 30);
  EXPECT_GE(elapsed, milliseconds{30});
}

TEST(EventLoopTest, WaitsForTimerWithoutSpinning) {
  EventLoop loop;
  loop.add_timer(milliseconds{200}, [&] { loop.stop(); });

  const auto cpu_time = [] {
    rusage usage{};
    EXPECT_EQ(getrusage(RUSAGE_THREAD, &usage), 0);
    return std::chrono::seconds{usage.ru_utime.tv_sec + usage.ru_stime.tv_sec} +
           std::chrono::microseconds{
             usage.ru_utime.tv_usec + usage.ru_stime.tv_usec
           };
  };
  const std::chrono::microseconds before = cpu_time();
  loop.run();

  EXPECT_LT(cpu_time() - before, milliseconds{100});
}

TEST(EventLoopTest, DoesNotRunCancelledTimer) {
  EventLoop loop;
  bool ran = false;
  const TimerId before_run =
    loop.add_timer(milliseconds{1}, [&] { ran = true; });
  loop.cancel_timer(before_run);
  loop.cancel_timer(before_run);
  loop.cancel_timer(TimerId{});

  // 同じ回に期限が来た、ほかのタイマーの中から取り消す
  TimerId other;
  loop.add_timer(milliseconds{0}, [&] { loop.cancel_timer(other); });
  other = loop.add_timer(milliseconds{0}, [&] { ran = true; });

  loop.add_timer(milliseconds{10}, [&] { loop.stop(); });
  loop.run();

  EXPECT_FALSE(ran);
}

TEST(EventLoopTest, ZeroDelayTimerDoesNotBlockOtherWork) {
  EventLoop loop;
  bool stop_ran = false;
  int count = 0;
  // 自分を足し続けるタイマーがあっても、post した処理が動く
  std::function<void()> again = [&] {
    if (++count == 1) {
      loop.post([&] {
        stop_ran = true;
        loop.stop();
      });
    }
    if (!stop_ran) {
      loop.add_timer(milliseconds{0}, again);
    }
  };
  loop.add_timer(milliseconds{0}, again);

  loop.run();

  EXPECT_TRUE(stop_ran);
}

TEST(EventLoopTest, HugeDelayDoesNotOverflow) {
  EventLoop loop;
  bool ran = false;
  loop.add_timer(EventLoop::Clock::duration::max(), [&] { ran = true; });
  loop.add_timer(milliseconds{1}, [&] { loop.stop(); });

  loop.run();

  EXPECT_FALSE(ran);
}

}  // namespace
}  // namespace ghost::net
