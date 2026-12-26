#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "ghost/net/event_loop.hpp"
#include "ghost/net/tcp_server.hpp"
#include "test_tcp.hpp"

namespace ghost::net {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

TEST(TcpServerTest, ClosesIdleConnection) {
  constexpr auto kTimeout = milliseconds{50};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.idle_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  const LoopThread thread(loop);
  Client client;
  const auto start = Clock::now();
  ASSERT_TRUE(client.connect(server));

  EXPECT_EQ(client.wait_end(), 0);
  EXPECT_GE(Clock::now() - start, kTimeout);
  EXPECT_EQ(handler.wait_closed(), CloseReason::kIdleTimeout);
}

TEST(TcpServerTest, RestartsIdleTimeoutAfterEachResponse) {
  constexpr auto kTimeout = milliseconds{500};
  constexpr auto kSendAfter = milliseconds{50};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.idle_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  Clock::time_point answered;
  handler.react = [&](ConnectionId id, std::string_view data) {
    answered = Clock::now();
    EXPECT_EQ(server.write(id, data), WriteResult::kAccepted);
    return used(data.size());
  };
  Clock::time_point closed;
  handler.closing = [&] { closed = Clock::now(); };
  LoopThread thread(loop);
  Client client;
  // 期限の途中で送る。測り直さないと、応答から kTimeout より早く閉じる。
  // ループを止めている間につなぐ。
  // テストのスレッドの遅れが期限に入らないようにする
  thread.run([&] {
    EXPECT_TRUE(client.connect(server));
    loop.add_timer(kSendAfter, [&] { EXPECT_TRUE(client.send("a")); });
  });
  ASSERT_EQ(client.receive_exactly(1), "a");

  EXPECT_EQ(handler.wait_closed(), CloseReason::kIdleTimeout);
  thread.stop();
  EXPECT_GE(closed - answered, kTimeout);
}

TEST(TcpServerTest, DoesNotApplyTimeoutsWhileProcessing) {
  constexpr auto kTimeout = milliseconds{200};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.idle_timeout = kTimeout;
  options.receive_timeout = kTimeout;
  options.send_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view) {
    server.set_processing(id, true);
    loop.add_timer(kTimeout * 2, [&, id] {
      EXPECT_EQ(server.write(id, "ok"), WriteResult::kAccepted);
      server.set_processing(id, false);
    });
    return used(1);
  };
  LoopThread thread(loop);
  Client client;
  // テストのスレッドの遅れが期限に入らないように、ループを止めて送る
  thread.run([&] {
    EXPECT_TRUE(client.connect(server));
    EXPECT_TRUE(client.send("a"));
  });

  EXPECT_EQ(client.receive_exactly(2), "ok");
  // 処理が終わると、またアイドルの期限が働く
  EXPECT_EQ(handler.wait_closed(), CloseReason::kIdleTimeout);
}

TEST(TcpServerTest, ClosesConnectionThatDoesNotFinishSendingData) {
  constexpr auto kTimeout = milliseconds{50};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.receive_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  handler.react = [](ConnectionId, std::string_view) { return used(0); };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  const auto start = Clock::now();

  // 少しずつ届いても、期限は延びない。延びると、送り続ける限り閉じられない
  while (client.send("a") && Clock::now() - start < kGuard &&
         handler.closed().empty()) {
    std::this_thread::yield();
  }

  EXPECT_EQ(handler.wait_closed(), CloseReason::kReceiveTimeout);
  EXPECT_GE(Clock::now() - start, kTimeout);
}

TEST(TcpServerTest, ClosesConnectionThatDoesNotReadResponse) {
  constexpr auto kTimeout = milliseconds{50};
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.send_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  const auto start = Clock::now();
  ASSERT_TRUE(client.send("a"));

  EXPECT_EQ(handler.wait_closed(), CloseReason::kSendTimeout);
  EXPECT_GE(Clock::now() - start, kTimeout);
}

TEST(TcpServerTest, AppliesReceiveTimeoutToPartialDataWithNothingLeft) {
  constexpr auto kTimeout = milliseconds{50};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.receive_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  handler.react = [](ConnectionId, std::string_view data) {
    return ReceiveResult{.used = data.size(), .partial = true};
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  const auto start = Clock::now();

  // 使った分があっても、期限は延びない
  while (client.send("a") && Clock::now() - start < kGuard &&
         handler.closed().empty()) {
    std::this_thread::yield();
  }

  EXPECT_EQ(handler.wait_closed(), CloseReason::kReceiveTimeout);
  EXPECT_GE(Clock::now() - start, kTimeout);
}

TEST(TcpServerTest, RestartsReceiveTimeoutForNextData) {
  constexpr auto kTimeout = milliseconds{500};
  constexpr auto kSendAfter = milliseconds{50};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.receive_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  Clock::time_point completed;
  handler.react = [&](ConnectionId, std::string_view data) {
    if (data.front() == ';') {
      completed = Clock::now();
      return used(1);
    }
    return ReceiveResult{.used = 1, .partial = true};
  };
  Clock::time_point closed;
  handler.closing = [&] { closed = Clock::now(); };
  LoopThread thread(loop);
  Client client;
  thread.run([&] {
    EXPECT_TRUE(client.connect(server));
    EXPECT_TRUE(client.send("a"));
    // 前のデータを終わらせ、同時に次のデータを始める
    loop.add_timer(kSendAfter, [&] { EXPECT_TRUE(client.send(";b")); });
  });

  EXPECT_EQ(handler.wait_closed(), CloseReason::kReceiveTimeout);
  thread.stop();
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"a", ";b", "b"}));
  EXPECT_GE(closed - completed, kTimeout);
}

TEST(TcpServerTest, DoesNotExtendReceiveTimeoutBySendingInTheMiddle) {
  // 応答を読み終えるのにかかる時間より、十分に長くする
  constexpr auto kTimeout = seconds{3};
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.receive_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  std::mutex mutex;
  std::condition_variable changed;
  bool may_read = false;
  Clock::time_point started;
  handler.react = [&](ConnectionId id, std::string_view data) {
    started = Clock::now();
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    // 受信の期限を過ぎるまで、送信を終わらせない
    loop.add_timer(kTimeout, [&] {
      const std::scoped_lock lock(mutex);
      may_read = true;
      changed.notify_all();
    });
    return ReceiveResult{.used = data.size(), .partial = true};
  };
  Clock::time_point closed;
  handler.closing = [&] { closed = Clock::now(); };
  LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  {
    std::unique_lock lock(mutex);
    ASSERT_TRUE(changed.wait_for(lock, kGuard, [&] { return may_read; }));
  }

  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  EXPECT_EQ(handler.wait_closed(), CloseReason::kReceiveTimeout);
  thread.stop();
  // 送信のあとに数え直すと、必ず 2 倍以上かかる
  EXPECT_LT(closed - started, kTimeout * 2);
}

TEST(TcpServerTest, RestartsReceiveTimeoutAfterProcessingPartialData) {
  constexpr auto kTimeout = milliseconds{200};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.receive_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  Clock::time_point resumed;
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, true);
    // 受信の期限より長く処理する
    loop.add_timer(kTimeout * 2, [&, id] {
      resumed = Clock::now();
      server.set_processing(id, false);
    });
    return ReceiveResult{.used = data.size(), .partial = true};
  };
  Clock::time_point closed;
  handler.closing = [&] { closed = Clock::now(); };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  EXPECT_EQ(handler.wait_closed(), CloseReason::kReceiveTimeout);
  thread.stop();
  // 処理していた時間は、期限に入らない
  EXPECT_GE(closed - resumed, kTimeout);
}

}  // namespace
}  // namespace ghost::net
