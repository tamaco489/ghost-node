#include "ghost/net/tcp_server.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "ghost/net/event_loop.hpp"
#include "test_tcp.hpp"
#include "unique_fd.hpp"

namespace ghost::net {
namespace {

using std::chrono::milliseconds;

TEST(TcpServerTest, ServesTwoPortsOnOneLoop) {
  EventLoop loop;
  RecordingHandler first_handler;
  RecordingHandler second_handler;
  TcpServer first(loop, make_options(), first_handler);
  TcpServer second(loop, make_options(), second_handler);
  first_handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(
      first.write(id, "1:" + std::string(data)), WriteResult::kAccepted
    );
    return used(data.size());
  };
  second_handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(
      second.write(id, "2:" + std::string(data)), WriteResult::kAccepted
    );
    return used(data.size());
  };
  const LoopThread thread(loop);

  Client to_first;
  Client to_second;
  ASSERT_TRUE(to_first.connect(first));
  ASSERT_TRUE(to_second.connect(second));
  // 同じ接続を続けて使う
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    ASSERT_TRUE(to_first.send("abc"));
    ASSERT_TRUE(to_second.send("xyz"));
    EXPECT_EQ(to_first.receive_exactly(5), "1:abc");
    EXPECT_EQ(to_second.receive_exactly(5), "2:xyz");
  }

  EXPECT_NE(first.port(), second.port());
  EXPECT_EQ(first.stats().accepted, 1U);
  EXPECT_EQ(first.stats().open, 1U);
  EXPECT_EQ(second.stats().accepted, 1U);
}

TEST(TcpServerTest, ConfiguresAcceptedSocket) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  ASSERT_TRUE(handler.wait_received(1));

  const int fd = client.server_fd();
  int no_delay = 0;
  socklen_t size = sizeof(no_delay);
  ASSERT_EQ(::getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &no_delay, &size), 0);
  EXPECT_NE(no_delay, 0);
  EXPECT_NE(::fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
  EXPECT_NE(::fcntl(fd, F_GETFD) & FD_CLOEXEC, 0);
}

TEST(TcpServerTest, RejectsInvalidOptions) {
  EventLoop loop;
  RecordingHandler handler;
  const auto create = [&](const std::function<void(TcpServerOptions&)>& edit) {
    TcpServerOptions options = make_options();
    edit(options);
    const TcpServer server(loop, options, handler);
  };

  EXPECT_THROW(
    create([](TcpServerOptions& o) { o.max_connections = 0; }),
    std::invalid_argument
  );
  EXPECT_THROW(
    create([](TcpServerOptions& o) { o.max_receive_buffer = 0; }),
    std::invalid_argument
  );
  EXPECT_THROW(
    create([](TcpServerOptions& o) { o.max_send_buffer = 0; }),
    std::invalid_argument
  );
  EXPECT_THROW(
    create([](TcpServerOptions& o) { o.send_timeout = {}; }),
    std::invalid_argument
  );
  EXPECT_THROW(
    create([](TcpServerOptions& o) { o.address = "localhost"; }),
    std::invalid_argument
  );

  const TcpServer server(loop, make_options(), handler);
  EXPECT_THROW(
    create([&](TcpServerOptions& o) { o.port = server.port(); }),
    std::system_error
  );
}

TEST(TcpServerTest, ClosesConnectionOverLimitAndCountsIt) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.max_connections = 2;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, data), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  std::vector<Client> clients(2);
  for (Client& client : clients) {
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send("a"));
    ASSERT_EQ(client.receive_exactly(1), "a");
  }

  Client over;
  ASSERT_TRUE(over.connect(server));
  EXPECT_EQ(over.wait_end(), 0);
  EXPECT_EQ(server.stats().rejected, 1U);
  EXPECT_EQ(server.stats().accepted, 2U);
  EXPECT_EQ(server.stats().open, 2U);
  EXPECT_TRUE(handler.closed().empty());

  // 空きができたら、また受け付ける
  clients.front().close();
  ASSERT_TRUE(handler.wait_closed());
  Client next;
  ASSERT_TRUE(next.connect(server));
  ASSERT_TRUE(next.send("b"));
  EXPECT_EQ(next.receive_exactly(1), "b");
}

TEST(TcpServerTest, ShutdownClosesIdleAndWaitsForProcessing) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, data == "work");
    return used(data.size());
  };
  handler.closing = [&] {
    if (server.stats().open == 0) {
      loop.stop();
    }
  };
  LoopThread thread(loop);
  Client idle;
  Client busy;
  ASSERT_TRUE(idle.connect(server));
  ASSERT_TRUE(idle.send("hello"));
  ASSERT_TRUE(handler.wait_received(1));
  ASSERT_TRUE(busy.connect(server));
  ASSERT_TRUE(busy.send("work"));
  const std::optional<ConnectionId> busy_id = handler.wait_received(2);
  ASSERT_TRUE(busy_id);

  loop.post([&] { server.begin_shutdown(); });

  EXPECT_EQ(idle.wait_end(), 0);
  EXPECT_EQ(handler.wait_closed(1), CloseReason::kShutdown);
  Client late;
  EXPECT_FALSE(late.connect(server));
  EXPECT_EQ(server.stats().open, 1U);

  loop.post([&] {
    server.set_processing(*busy_id, false);
    EXPECT_EQ(server.write(*busy_id, "done"), WriteResult::kAccepted);
  });
  EXPECT_EQ(busy.receive_exactly(4), "done");
  EXPECT_EQ(busy.wait_end(), 0);
  thread.join();
  EXPECT_EQ(handler.wait_closed(2), CloseReason::kShutdown);
}

TEST(TcpServerTest, ShutdownWaitsForPartialData) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (data == "head") {
      return ReceiveResult{.used = data.size(), .partial = true};
    }
    EXPECT_EQ(server.write(id, "done"), WriteResult::kAccepted);
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("head"));
  ASSERT_TRUE(handler.wait_received(1));

  thread.run([&] { server.begin_shutdown(); });
  thread.wait_turn();
  thread.wait_turn();
  EXPECT_TRUE(handler.closed().empty());
  // 残りがない間は、on_receive を呼ばない
  EXPECT_EQ(handler.received().size(), 1U);

  ASSERT_TRUE(client.send("body"));
  EXPECT_EQ(client.receive_exactly(4), "done");
  EXPECT_EQ(client.wait_end(), 0);
  EXPECT_EQ(handler.wait_closed(), CloseReason::kShutdown);
}

TEST(TcpServerTest, ShutdownWaitsForResponseBeingSent) {
  const std::string response = make_pattern(kLargeSize);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  ASSERT_TRUE(handler.wait_received(1));

  thread.run([&] { server.begin_shutdown(); });
  thread.wait_turn();
  thread.wait_turn();
  EXPECT_TRUE(handler.closed().empty());

  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  EXPECT_EQ(client.wait_end(), 0);
  EXPECT_EQ(handler.wait_closed(), CloseReason::kShutdown);
}

TEST(TcpServerTest, DestructorClosesConnectionsAndTimers) {
  EventLoop loop;
  RecordingHandler handler;
  LoopThread thread(loop);
  TcpServerOptions options = make_options();
  // 壊す前に切れない長さにする。切れると、接続とタイマーが残らない
  constexpr auto kIdleTimeout = milliseconds{200};
  options.idle_timeout = kIdleTimeout;
  std::unique_ptr<TcpServer> server;
  thread.run([&] {
    server = std::make_unique<TcpServer>(loop, options, handler);
  });
  Client client;
  ASSERT_TRUE(client.connect(*server));

  thread.run([&] { server.reset(); });

  // 受け付ける前なら RST、あとなら FIN になる
  const int error = client.wait_end();
  EXPECT_TRUE(error == 0 || error == ECONNRESET);
  // 残ったタイマーがあれば、壊れた TcpServer を触る
  thread.run([&] { loop.add_timer(kIdleTimeout * 2, [&] { loop.stop(); }); });
  thread.join();
}

// fd の上限を、次の 1 つが作れない値まで下げ、壊れるときに戻す。
class FdLimit {
 public:
  FdLimit() {
    EXPECT_EQ(::getrlimit(RLIMIT_NOFILE, &original_), 0);
    const UniqueFd next(::fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 0));
    EXPECT_TRUE(static_cast<bool>(next));
    rlimit lowered = original_;
    lowered.rlim_cur = static_cast<rlim_t>(next.get());
    EXPECT_EQ(::setrlimit(RLIMIT_NOFILE, &lowered), 0);
  }
  ~FdLimit() { EXPECT_EQ(::setrlimit(RLIMIT_NOFILE, &original_), 0); }

  FdLimit(const FdLimit&) = delete;
  FdLimit& operator=(const FdLimit&) = delete;
  FdLimit(FdLimit&&) = delete;
  FdLimit& operator=(FdLimit&&) = delete;

 private:
  rlimit original_{};
};

TEST(TcpServerTest, PausesAcceptWhenFdsRunOut) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, data), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client;
  {
    const FdLimit limit;
    const Clock::time_point start = Clock::now();
    ASSERT_TRUE(client.connect(server));
    // 空回りすると、3 回の失敗がすぐに起きる
    while (server.stats().accept_paused < 3 && Clock::now() - start < kGuard) {
      std::this_thread::yield();
    }
    EXPECT_GE(server.stats().accept_paused, 3U);
    EXPECT_GE(Clock::now() - start, milliseconds{150});
    EXPECT_EQ(server.stats().accepted, 0U);
  }

  // fd が空くと、待っていた接続を受け付ける
  ASSERT_TRUE(client.send("a"));
  EXPECT_EQ(client.receive_exactly(1), "a");
}

}  // namespace
}  // namespace ghost::net
