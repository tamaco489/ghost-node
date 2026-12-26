#include "worker_pool.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

#include "test_connection.hpp"
#include "test_gate.hpp"

namespace ghost::server {
namespace {

using Delivery = WorkerPool::Delivery;

Connections make_connections(std::size_t count) {
  Connections connections;
  while (connections.size() < count) {
    connections.push_back(fake_connect());
  }
  return connections;
}

// gate を通るまで待つ処理。
WorkerPool::Job wait_at(Gate& gate) {
  return [&gate](db::Connection&) -> Delivery {
    gate.pass();
    return {};
  };
}

TEST(WorkerPool, RunsJobsOnAllThreadsWithTheirOwnConnections) {
  constexpr int kThreads = 4;
  constexpr int kRounds = 3;
  std::mutex mutex;
  // スレッドと、そこで受け取った接続の組
  std::set<std::pair<std::thread::id, const db::Connection*>> used;
  std::atomic<bool> all_ran_together = true;
  // スレッドが触り終える前に壊さないように、pool より先に宣言する
  std::deque<TimedLatch> latches;
  WorkerPool pool(make_connections(kThreads), kThreads);
  for (int round = 0; round < kRounds; ++round) {
    TimedLatch& all_running = latches.emplace_back(kThreads);
    TimedLatch& done = latches.emplace_back(kThreads);
    for (int i = 0; i < kThreads; ++i) {
      ASSERT_TRUE(pool.try_submit(
          [&](db::Connection& connection) -> Delivery {
            // 同時に動かなければ、そろわない
            all_running.count_down();
            if (!all_running.wait()) {
              all_ran_together = false;
            }
            {
              const std::scoped_lock lock(mutex);
              used.emplace(std::this_thread::get_id(), &connection);
            }
            return [&done] { done.count_down(); };
          },
          Admission::kFirst));
    }
    ASSERT_TRUE(done.wait());
  }

  EXPECT_TRUE(all_ran_together);
  // 何回動かしても、組は増えない
  EXPECT_EQ(used.size(), kThreads);
  std::set<const db::Connection*> connections;
  for (const auto& [thread, connection] : used) {
    connections.insert(connection);
  }
  EXPECT_EQ(connections.size(), kThreads);
}

TEST(WorkerPool, DeliversAfterJobIsOver) {
  TimedLatch delivered(1);
  bool running = true;
  long uses = 0;
  auto held = std::make_shared<int>(0);
  const std::weak_ptr<int> watched = held;
  WorkerPool pool(make_connections(1), 1);
  ASSERT_TRUE(pool.try_submit(
      [&, held = std::move(held)](db::Connection&) -> Delivery {
        return [&] {
          running = pool.has_running_job();
          uses = watched.use_count();
          delivered.count_down();
        };
      },
      Admission::kFirst));
  ASSERT_TRUE(delivered.wait());
  EXPECT_FALSE(running) << "結果を渡すときに、まだ動いているように見える";
  EXPECT_EQ(uses, 0) << "結果を渡すときに、処理が持っているものが残っている";
}

TEST(WorkerPool, RejectsJobWhenQueueIsFull) {
  Gate gate;
  TimedLatch queued_ran(2);
  WorkerPool pool(make_connections(1), 2);
  const GateOpener opener(gate);
  ASSERT_TRUE(pool.try_submit(wait_at(gate), Admission::kFirst));
  ASSERT_TRUE(gate.wait_entered());

  const auto count_down = [&](db::Connection&) -> Delivery {
    queued_ran.count_down();
    return {};
  };
  // 動いている処理は、キューの数に入らない
  EXPECT_TRUE(pool.try_submit(count_down, Admission::kFirst));
  EXPECT_TRUE(pool.try_submit(count_down, Admission::kFirst));
  EXPECT_FALSE(pool.try_submit(count_down, Admission::kFirst));

  gate.open();
  EXPECT_TRUE(queued_ran.wait());
}

TEST(WorkerPool, AcceptsContinuationWhenQueueIsFull) {
  Gate gate;
  TimedLatch queued_ran(2);
  WorkerPool pool(make_connections(1), 1);
  const GateOpener opener(gate);
  ASSERT_TRUE(pool.try_submit(wait_at(gate), Admission::kFirst));
  ASSERT_TRUE(gate.wait_entered());

  const auto count_down = [&](db::Connection&) -> Delivery {
    queued_ran.count_down();
    return {};
  };
  EXPECT_TRUE(pool.try_submit(count_down, Admission::kFirst));
  EXPECT_TRUE(pool.try_submit(count_down, Admission::kContinuation));
  EXPECT_FALSE(pool.try_submit(count_down, Admission::kFirst));

  gate.open();
  EXPECT_TRUE(queued_ran.wait());
}

TEST(WorkerPool, StopDiscardsQueuedJobsAndKeepsRunningOne) {
  Gate gate;
  std::atomic<bool> queued_ran = false;
  const auto held = std::make_shared<int>(0);
  {
    WorkerPool pool(make_connections(1), 1);
    const GateOpener opener(gate);
    EXPECT_FALSE(pool.has_running_job());
    ASSERT_TRUE(pool.try_submit(wait_at(gate), Admission::kFirst));
    ASSERT_TRUE(gate.wait_entered());
    ASSERT_TRUE(pool.try_submit(
        [&queued_ran, held](db::Connection&) -> Delivery {
          queued_ran = true;
          return {};
        },
        Admission::kFirst));

    pool.request_stop();
    EXPECT_TRUE(pool.has_running_job());
    EXPECT_EQ(held.use_count(), 1) << "捨てた処理が残っている";
    EXPECT_FALSE(pool.try_submit(wait_at(gate), Admission::kFirst));
    EXPECT_FALSE(pool.try_submit(wait_at(gate), Admission::kContinuation));
    gate.open();
  }
  EXPECT_FALSE(queued_ran);
}

TEST(WorkerPool, RejectsZeroOptions) {
  EXPECT_THROW(WorkerPool({}, 1), std::invalid_argument);
  EXPECT_THROW(WorkerPool(make_connections(1), 0), std::invalid_argument);
}

}  // namespace
}  // namespace ghost::server
