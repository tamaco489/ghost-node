#include <gtest/gtest.h>
#include <poll.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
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

// サーバー側のソケットに RST が届くのを待つ。
void wait_reset(int server_fd) {
  pollfd entry{.fd = server_fd, .events = 0, .revents = 0};
  EXPECT_EQ(
    ::poll(&entry, 1, static_cast<int>(milliseconds{kGuard}.count())), 1
  );
}

TEST(TcpServerTest, DropsLateResponseAndDoesNotWriteToReusedFd) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, true);
    return used(data.size());
  };
  LoopThread thread(loop);
  Client gone;
  ASSERT_TRUE(gone.connect(server));
  ASSERT_TRUE(gone.send("a"));
  const std::optional<ConnectionId> old_id = handler.wait_received(1);
  ASSERT_TRUE(old_id);
  const int old_fd = gone.server_fd();

  gone.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kDisconnected);

  Client next;
  ASSERT_TRUE(next.connect(server));
  ASSERT_TRUE(next.send("b"));
  const std::optional<ConnectionId> new_id = handler.wait_received(2);
  ASSERT_TRUE(new_id);
  // 同じ fd を引き継いだことを確かめる。違えば、このテストの意味がない
  ASSERT_EQ(next.server_fd(), old_fd);
  EXPECT_NE(old_id, new_id);

  thread.run([&] {
    EXPECT_EQ(server.write(*old_id, "old"), WriteResult::kNotOpen);
    EXPECT_EQ(server.finish(*old_id, "old"), WriteResult::kNotOpen);
    server.set_processing(*old_id, false);
    server.close(*old_id);
    EXPECT_EQ(server.write(*new_id, "new"), WriteResult::kAccepted);
  });
  EXPECT_EQ(next.receive_exactly(3), "new");
  EXPECT_EQ(handler.closed().size(), 1U);
}

TEST(TcpServerTest, ReportsCompletedWhenPeerClosesAfterResponse) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, true);
    EXPECT_EQ(server.write(id, data), WriteResult::kAccepted);
    server.set_processing(id, false);
    return used(data.size());
  };
  const LoopThread thread(loop);

  Client with_fin;
  ASSERT_TRUE(with_fin.connect(server));
  ASSERT_TRUE(with_fin.send("a"));
  ASSERT_EQ(with_fin.receive_exactly(1), "a");
  with_fin.close();
  EXPECT_EQ(handler.wait_closed(1), CloseReason::kCompleted);

  Client with_rst;
  ASSERT_TRUE(with_rst.connect(server));
  ASSERT_TRUE(with_rst.send("a"));
  ASSERT_EQ(with_rst.receive_exactly(1), "a");
  with_rst.reset();
  EXPECT_EQ(handler.wait_closed(2), CloseReason::kCompleted);
  EXPECT_EQ(server.stats().open, 0U);
}

// データを受け取るたびに react を呼ぶ接続から、相手が離れる場合を確かめる。
// どの離れ方でも、kDisconnected になる。
void expect_disconnected_on_leaving(
  const std::function<
    ReceiveResult(TcpServer&, ConnectionId, std::string_view)>& react
) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    return react(server, id, data);
  };
  const LoopThread thread(loop);
  std::size_t count = 0;
  for (const auto& [name, leave] : kLeavings) {
    SCOPED_TRACE(name);
    Client client(kSmallBuffer);
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send("a"));
    ++count;
    ASSERT_TRUE(handler.wait_received(count));
    leave(client);
    EXPECT_EQ(handler.wait_closed(count), CloseReason::kDisconnected);
  }
  EXPECT_EQ(server.stats().open, 0U);
}

TEST(TcpServerTest, ReportsDisconnectedWhenPeerLeavesWhileProcessing) {
  ASSERT_NO_FATAL_FAILURE(expect_disconnected_on_leaving(
    [](TcpServer& server, ConnectionId id, std::string_view data) {
      server.set_processing(id, true);
      return used(data.size());
    }
  ));
}

TEST(TcpServerTest, ReportsDisconnectedWhenPeerLeavesBeforeResponseIsWritten) {
  const std::string response = make_pattern(kLargeSize);
  ASSERT_NO_FATAL_FAILURE(expect_disconnected_on_leaving(
    [&response](TcpServer& server, ConnectionId id, std::string_view data) {
      EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
      return used(data.size());
    }
  ));
}

TEST(TcpServerTest, ReportsDisconnectedWhenPeerLeavesWithUnusedData) {
  ASSERT_NO_FATAL_FAILURE(expect_disconnected_on_leaving(
    [](TcpServer&, ConnectionId, std::string_view) { return used(0); }
  ));
}

TEST(TcpServerTest, ReportsDisconnectedWhenPeerLeavesInTheMiddleOfData) {
  // 届いた分はすべて使い、残りはない
  ASSERT_NO_FATAL_FAILURE(expect_disconnected_on_leaving(
    [](TcpServer&, ConnectionId, std::string_view data) {
      return ReceiveResult{.used = data.size(), .partial = true};
    }
  ));
}

TEST(TcpServerTest, DetectsDisconnectWhileReceiveBufferIsFull) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.max_receive_buffer = 4;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view) {
    server.set_processing(id, true);
    return used(0);
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("abcdefgh"));
  ASSERT_TRUE(handler.wait_received(1));

  // いっぱいなだけで、切断とみなさない
  thread.wait_turn();
  thread.wait_turn();
  EXPECT_TRUE(handler.closed().empty());
  EXPECT_EQ(server.stats().open, 1U);

  client.close();

  EXPECT_EQ(handler.wait_closed(), CloseReason::kDisconnected);
}

TEST(TcpServerTest, ReportsDisconnectedWhenDataAndFinArriveTogether) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, data), WriteResult::kAccepted);
    return used(data.size());
  };
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  client.shutdown_write();
  ASSERT_TRUE(client.wait_fin_acknowledged());

  // データと FIN が届いてから、ループを動かす
  const LoopThread thread(loop);

  EXPECT_EQ(handler.wait_closed(), CloseReason::kDisconnected);
  EXPECT_EQ(handler.received(), std::vector<std::string>{"a"});
  // 間に合っていない応答は、書き終えたと知らせない
  EXPECT_EQ(handler.sent_count(), 0U);
}

TEST(TcpServerTest, HandlesDisconnectBeforePostedResponse) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, true);
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  const std::optional<ConnectionId> id = handler.wait_received(1);
  ASSERT_TRUE(id);

  // 切断と、渡された処理が、同じ回に届くようにする
  WriteResult result = WriteResult::kAccepted;
  bool fin_arrived = false;
  thread.run([&] {
    client.shutdown_write();
    fin_arrived = client.wait_fin_acknowledged();
    loop.post([&] { result = server.write(*id, "late"); });
  });
  thread.wait_turn();

  ASSERT_TRUE(fin_arrived);
  EXPECT_EQ(result, WriteResult::kNotOpen);
  EXPECT_EQ(handler.wait_closed(), CloseReason::kDisconnected);
}

TEST(TcpServerTest, SurvivesWriteToResetConnection) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, true);
    return used(data.size());
  };
  LoopThread thread(loop);
  for (std::size_t i = 1; i <= 2; ++i) {
    const bool use_finish = i == 2;
    SCOPED_TRACE(use_finish);
    Client client;
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send("a"));
    const std::optional<ConnectionId> id = handler.wait_received(i);
    ASSERT_TRUE(id);

    bool fin_arrived = false;
    thread.run([&] {
      // FIN のあとの RST では、send が EPIPE になる。
      // MSG_NOSIGNAL がないと、ここで SIGPIPE を受けて落ちる
      const int server_fd = client.server_fd();
      client.shutdown_write();
      fin_arrived = client.wait_fin_acknowledged();
      client.reset();
      wait_reset(server_fd);
      EXPECT_EQ(
        use_finish ? server.finish(*id, "late") : server.write(*id, "late"),
        WriteResult::kAccepted
      );
      server.set_processing(*id, false);
      // 上の層の呼び出しの中では知らせない
      EXPECT_EQ(handler.closed().size(), i - 1);
    });
    ASSERT_TRUE(fin_arrived);

    EXPECT_EQ(handler.wait_closed(i), CloseReason::kDisconnected);
  }
}

TEST(TcpServerTest, CloseDropsConnectionWithoutResponse) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.close(id);
    EXPECT_EQ(server.write(id, data), WriteResult::kNotOpen);
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  EXPECT_EQ(client.wait_end(), 0);
  thread.wait_turn();
  EXPECT_EQ(server.stats().open, 0U);
  EXPECT_TRUE(handler.closed().empty());
}

TEST(TcpServerTest, FinishDeliversResponseToPeerThatIsStillSending) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view) {
    EXPECT_EQ(server.finish(id, "stop"), WriteResult::kAccepted);
    EXPECT_EQ(server.write(id, "more"), WriteResult::kNotOpen);
    return used(0);
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));

  // 読み捨てないと、途中で RST になり、送り終えられないか応答が消える
  ASSERT_TRUE(client.send(make_pattern(kLargeSize)));
  EXPECT_EQ(client.receive_exactly(4), "stop");
  EXPECT_EQ(client.wait_end(), 0);
  EXPECT_TRUE(handler.closed().empty());

  client.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
  EXPECT_EQ(handler.received().size(), 1U);
}

TEST(TcpServerTest, FinishClosesAfterDrainTimeout) {
  constexpr auto kTimeout = milliseconds{50};
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.drain_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.finish(id, "bye"), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  const Clock::time_point start = Clock::now();
  ASSERT_TRUE(client.send("a"));
  EXPECT_EQ(client.receive_exactly(3), "bye");
  EXPECT_EQ(client.wait_end(), 0);

  // 閉じずに送り続けても、期限で閉じられる
  while (client.send("x") && Clock::now() - start < kGuard) {
    std::this_thread::yield();
  }

  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
  EXPECT_GE(Clock::now() - start, kTimeout);
  EXPECT_LT(Clock::now() - start, kGuard);
  EXPECT_EQ(server.stats().open, 0U);
}

TEST(TcpServerTest, ReportsCompletedWhenFinishedInTheMiddleOfData) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (data != "head") {
      EXPECT_EQ(server.finish(id, "stop"), WriteResult::kAccepted);
    }
    return ReceiveResult{.used = data.size(), .partial = true};
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("head"));
  ASSERT_TRUE(handler.wait_received(1));
  ASSERT_TRUE(client.send("body"));
  EXPECT_EQ(client.receive_exactly(4), "stop");
  EXPECT_EQ(client.wait_end(), 0);

  client.close();

  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
}

}  // namespace
}  // namespace ghost::net
