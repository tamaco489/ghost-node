#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ghost/server/server.hpp"
#include "test_gate.hpp"
#include "test_server.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

// 待つ処理が渡した Wake を、テストから呼べるように残す。
class WakeBox {
 public:
  void put(Wake wake) {
    {
      const std::scoped_lock lock(mutex_);
      wakes_.push_back(std::move(wake));
    }
    stored_.release();
  }

  // まだ待っていない 1 件が入るのを待つ。入らなければ false を返す。
  [[nodiscard]] bool wait_stored() { return stored_.try_acquire_for(kGuard); }

  void wake_all() {
    std::vector<Wake> wakes;
    {
      const std::scoped_lock lock(mutex_);
      wakes = wakes_;
    }
    for (const Wake& wake : wakes) {
      wake();
    }
  }

 private:
  std::mutex mutex_;
  std::vector<Wake> wakes_;
  std::counting_semaphore<> stored_{0};
};

Handler suspend_in(WakeBox& box, std::atomic<int>& resumed) {
  return [&](const ExchangePtr&) {
    return Suspend{.start = [&](Wake wake) { box.put(std::move(wake)); },
                   .next =
                       [&] {
                         ++resumed;
                         return text("resumed");
                       }};
  };
}

// ワーカーは 1 本なので、
// 待つ処理がワーカーを持っていれば、起こす処理が始まらない
TEST(ServerSuspend, ResumesOnLoopWhenWorkerWakes) {
  WakeBox box;
  std::thread::id start_thread;
  std::thread::id next_thread;
  Server::Router load;
  load.add("GET", "/suspend", [&](const ExchangePtr&) {
    return Suspend{.start =
                       [&](Wake wake) {
                         start_thread = std::this_thread::get_id();
                         box.put(std::move(wake));
                       },
                   .next =
                       [&] {
                         next_thread = std::this_thread::get_id();
                         return on_worker(
                             WorkerGroup::kGeneral,
                             [](db::Connection&) { return std::string("ok"); },
                             text);
                       }};
  });
  load.add("GET", "/wake", [&](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral,
        [&](db::Connection&) {
          box.wake_all();
          return std::string("woke");
        },
        text);
  });
  RunningServer server(std::move(load));
  Client waiting(server->load_port());
  waiting.send(request("GET", "/suspend"));
  ASSERT_TRUE(box.wait_stored());
  Client waker(server->load_port());
  waker.send(request("GET", "/wake"));
  EXPECT_EQ(waker.receive().body, "woke");
  EXPECT_EQ(waiting.receive().body, "ok");
  server.stop();
  EXPECT_EQ(start_thread, next_thread);
}

TEST(ServerSuspend, ResumesOnceEvenIfWokenInStartAndTwice) {
  std::atomic<int> resumed = 0;
  Server::Router load;
  load.add("GET", "/", [&](const ExchangePtr&) {
    return Suspend{.start =
                       [](const Wake& wake) {
                         wake();
                         wake();
                       },
                   .next =
                       [&] {
                         ++resumed;
                         return text("ok");
                       }};
  });
  RunningServer server(std::move(load));
  Client client(server->load_port());
  client.send(request("GET", "/") + request("GET", "/"));
  EXPECT_EQ(client.receive().body, "ok");
  EXPECT_EQ(client.receive().body, "ok");
  server.stop();
  EXPECT_EQ(resumed, 2);
}

TEST(ServerSuspend, Returns500OnceWhenStartFails) {
  WakeBox box;
  std::atomic<int> resumed = 0;
  Server::Router load;
  load.add("GET", "/", [&](const ExchangePtr&) {
    return Suspend{.start =
                       [&](Wake wake) {
                         box.put(std::move(wake));
                         throw std::runtime_error("failed");
                       },
                   .next =
                       [&] {
                         ++resumed;
                         return text("unreachable");
                       }};
  });
  load.add("GET", "/ok", respond_with("ok"));
  RunningServer server(std::move(load));
  Client client(server->load_port());
  client.send(request("GET", "/"));
  EXPECT_EQ(client.receive().status, 500);
  // 失敗したあとに起こしても、応答は増えない
  box.wake_all();
  client.send(request("GET", "/ok"));
  EXPECT_EQ(client.receive().body, "ok");
  server.stop();
  EXPECT_EQ(resumed, 0);
}

TEST(ServerSuspend, StopWaitsForSuspendedRequestOfDisconnectedClient) {
  WakeBox box;
  std::atomic<int> resumed = 0;
  Server::Router load;
  load.add("GET", "/", suspend_in(box, resumed));
  RunningServer server(std::move(load));
  {
    Client client(server->load_port());
    client.send(request("GET", "/"));
    ASSERT_TRUE(box.wait_stored());
  }
  ASSERT_TRUE(server.wait_no_connections());
  server->request_stop();
  box.wake_all();
  server.join();
  EXPECT_EQ(resumed, 1);
}

TEST(ServerSuspend, IgnoresWakeAfterStopTimeoutAndDestruction) {
  WakeBox box;
  std::atomic<int> resumed = 0;
  auto options = make_options();
  options.stop_timeout = milliseconds{50};
  {
    Server::Router load;
    load.add("GET", "/", suspend_in(box, resumed));
    // タイマーと一緒に壊れるときに起こす。ループを壊している途中になる
    load.add("GET", "/timer", [&](const ExchangePtr&) {
      const std::shared_ptr<void> waker(nullptr,
                                        [&](void*) { box.wake_all(); });
      return Wait{.delay = kGuard, .next = [waker] { return text("late"); }};
    });
    load.add("GET", "/ok", respond_with("ok"));
    RunningServer server(std::move(load), {}, options);
    Client client(server->load_port());
    client.send(request("GET", "/"));
    ASSERT_TRUE(box.wait_stored());
    Client timer(server->load_port());
    timer.send(request("GET", "/timer"));
    // timer が届いてから止める
    Client other(server->load_port());
    other.send(request("GET", "/ok"));
    EXPECT_EQ(other.receive().body, "ok");
    server.stop();
  }
  box.wake_all();
  EXPECT_EQ(resumed, 0);
}

}  // namespace
}  // namespace ghost::server
