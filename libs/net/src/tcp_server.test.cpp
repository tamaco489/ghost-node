#include "ghost/net/tcp_server.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "ghost/net/event_loop.hpp"
#include "unique_fd.hpp"

namespace ghost::net {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using Clock = std::chrono::steady_clock;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr auto kGuard = seconds{20};
// テストの中では来ない期限
constexpr auto kNever = seconds{60};

TcpServerOptions make_options() {
  TcpServerOptions options;
  options.max_connections = 16;
  options.max_receive_buffer = std::size_t{64} * 1024;
  options.max_send_buffer = std::size_t{32} * 1024 * 1024;
  options.idle_timeout = kNever;
  options.receive_timeout = kNever;
  options.send_timeout = kNever;
  options.drain_timeout = kNever;
  return options;
}

// データを使い終え、途中ではないという結果。
ReceiveResult used(std::size_t size) {
  return {.used = size, .partial = false};
}

struct Closed {
  ConnectionId id;
  CloseReason reason;
};

// 届いたことを記録し、テストのスレッドが待てるようにする。
// on_receive の処理は、テストごとに react で決める。
class RecordingHandler : public ConnectionHandler {
 public:
  using React = std::function<ReceiveResult(ConnectionId, std::string_view)>;

  ReceiveResult on_receive(ConnectionId id, std::string_view data) override {
    {
      const std::scoped_lock lock(mutex_);
      received_.emplace_back(id, data);
    }
    changed_.notify_all();
    return react ? react(id, data) : used(data.size());
  }

  void on_sent(ConnectionId id, Clock::time_point sent_at) override {
    if (sending) {
      sending(id);
    }
    {
      const std::scoped_lock lock(mutex_);
      sent_.push_back(sent_at);
    }
    changed_.notify_all();
  }

  void on_close(ConnectionId id, CloseReason reason) override {
    if (closing) {
      closing();
    }
    {
      const std::scoped_lock lock(mutex_);
      closed_.push_back({id, reason});
    }
    changed_.notify_all();
  }

  // count 回目の on_receive を待ち、その接続の番号を返す。
  std::optional<ConnectionId> wait_received(std::size_t count) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait_for(lock, kGuard,
                           [&] { return received_.size() >= count; })) {
      ADD_FAILURE() << "on_receive が呼ばれない";
      return std::nullopt;
    }
    return received_.at(count - 1).first;
  }

  // count 回目の on_close を待ち、その理由を返す。
  std::optional<CloseReason> wait_closed(std::size_t count = 1) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait_for(lock, kGuard,
                           [&] { return closed_.size() >= count; })) {
      ADD_FAILURE() << "on_close が呼ばれない";
      return std::nullopt;
    }
    return closed_.at(count - 1).reason;
  }

  std::vector<std::string> received() {
    const std::scoped_lock lock(mutex_);
    std::vector<std::string> data;
    data.reserve(received_.size());
    for (const auto& entry : received_) {
      data.push_back(entry.second);
    }
    return data;
  }

  // count 回目の on_sent を待ち、書き終えた時刻を返す。
  Clock::time_point wait_sent(std::size_t count = 1) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait_for(lock, kGuard,
                           [&] { return sent_.size() >= count; })) {
      ADD_FAILURE() << "on_sent が呼ばれない";
      return {};
    }
    return sent_.at(count - 1);
  }

  std::size_t sent_count() {
    const std::scoped_lock lock(mutex_);
    return sent_.size();
  }

  std::vector<Closed> closed() {
    const std::scoped_lock lock(mutex_);
    return closed_;
  }

  // どれも、ループを動かす前に決める
  React react;
  std::function<void(ConnectionId)> sending;
  std::function<void()> closing;

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<std::pair<ConnectionId, std::string>> received_;
  std::vector<Clock::time_point> sent_;
  std::vector<Closed> closed_;
};

// 別のスレッドでループを動かし、壊れるときに止める。
class LoopThread {
 public:
  explicit LoopThread(EventLoop& loop)
      : loop_(loop), thread_([&loop] { loop.run(); }) {}
  ~LoopThread() { stop(); }

  LoopThread(const LoopThread&) = delete;
  LoopThread& operator=(const LoopThread&) = delete;
  LoopThread(LoopThread&&) = delete;
  LoopThread& operator=(LoopThread&&) = delete;

  void stop() {
    if (thread_.joinable()) {
      loop_.stop();
      thread_.join();
    }
  }

  // ループが自分で終わるのを待つ。
  void join() { thread_.join(); }

  // ループのスレッドで動かし、終わるのを待つ。
  void run(const std::function<void()>& task) {
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
    loop_.post([&] {
      task();
      const std::scoped_lock lock(mutex);
      done = true;
      changed.notify_all();
    });
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return done; });
  }

 private:
  EventLoop& loop_;
  std::jthread thread_;
};

// ブロックするソケットの相手側。待ちには期限を付ける。
class Client {
 public:
  explicit Client(int receive_buffer = 0)
      : fd_(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
    EXPECT_TRUE(static_cast<bool>(fd_));
    timeval guard{};
    guard.tv_sec = kGuard.count();
    set_option(SOL_SOCKET, SO_RCVTIMEO, guard);
    set_option(SOL_SOCKET, SO_SNDTIMEO, guard);
    if (receive_buffer > 0) {
      set_option(SOL_SOCKET, SO_RCVBUF, receive_buffer);
    }
  }

  [[nodiscard]] bool connect(const TcpServer& server) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(server.port());
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return ::connect(fd_.get(), reinterpret_cast<const sockaddr*>(&address),
                     sizeof(address)) == 0;
  }

  // すべて送れたら true を返す。
  bool send(std::string_view data) {
    while (!data.empty()) {
      const ssize_t size =
          ::send(fd_.get(), data.data(), data.size(), MSG_NOSIGNAL);
      if (size <= 0) {
        return false;
      }
      data.remove_prefix(static_cast<std::size_t>(size));
    }
    return true;
  }

  // 1 回だけ読む。相手が閉じたら空、失敗したら nullopt を返す。
  std::optional<std::string> receive_some(std::size_t max) {
    std::string data(max, '\0');
    const ssize_t size = ::recv(fd_.get(), data.data(), data.size(), 0);
    if (size < 0) {
      return std::nullopt;
    }
    data.resize(static_cast<std::size_t>(size));
    return data;
  }

  // ちょうど size バイトを読む。途中で終わったら、そこまでを返す。
  std::string receive_exactly(std::size_t size) {
    constexpr std::size_t kChunk = std::size_t{64} * 1024;
    std::string data;
    while (data.size() < size) {
      const auto part = receive_some(std::min(kChunk, size - data.size()));
      if (!part || part->empty()) {
        break;
      }
      data += *part;
    }
    return data;
  }

  // 相手が閉じるのを待つ。FIN なら 0、失敗なら errno を返す。
  int wait_end() {
    char byte = 0;
    const ssize_t size = ::recv(fd_.get(), &byte, 1, 0);
    EXPECT_LE(size, 0) << "データが届いた";
    return size < 0 ? errno : 0;
  }

  // 届いていて、まだ読んでいないバイト数。
  [[nodiscard]] int readable_size() const {
    int size = 0;
    EXPECT_EQ(::ioctl(fd_.get(), FIONREAD, &size), 0);
    return size;
  }

  void shutdown_write() { EXPECT_EQ(::shutdown(fd_.get(), SHUT_WR), 0); }
  void close() { fd_.reset(); }

  // shutdown_write の FIN が、サーバー側のソケットに届くのを待つ。
  // 届かなければ false を返す。
  [[nodiscard]] bool wait_fin_acknowledged() {
    const auto start = Clock::now();
    while (Clock::now() - start < kGuard) {
      tcp_info info{};
      socklen_t size = sizeof(info);
      if (::getsockopt(fd_.get(), IPPROTO_TCP, TCP_INFO, &info, &size) != 0) {
        return false;
      }
      if (info.tcpi_state == TCP_FIN_WAIT2) {
        return true;
      }
    }
    return false;
  }

  // RST を送って閉じる。
  void reset() {
    linger option{};
    option.l_onoff = 1;
    set_option(SOL_SOCKET, SO_LINGER, option);
    fd_.reset();
  }

  // 同じプロセスの中にある、サーバー側の fd を探す。
  [[nodiscard]] int server_fd() const {
    sockaddr_in mine{};
    socklen_t size = sizeof(mine);
    EXPECT_EQ(
        ::getsockname(fd_.get(), reinterpret_cast<sockaddr*>(&mine), &size), 0);
    constexpr int kMaxFd = 1024;
    for (int fd = 0; fd < kMaxFd; ++fd) {
      sockaddr_in peer{};
      size = sizeof(peer);
      if (::getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &size) == 0 &&
          peer.sin_family == AF_INET && peer.sin_port == mine.sin_port) {
        return fd;
      }
    }
    ADD_FAILURE() << "サーバー側の fd が見つからない";
    return -1;
  }

 private:
  template <typename T>
  void set_option(int level, int name, const T& value) {
    EXPECT_EQ(::setsockopt(fd_.get(), level, name, &value, sizeof(value)), 0);
  }

  UniqueFd fd_;
};

// サーバー側のソケットに RST が届くのを待つ。
void wait_reset(int server_fd) {
  pollfd entry{.fd = server_fd, .events = 0, .revents = 0};
  EXPECT_EQ(::poll(&entry, 1, static_cast<int>(milliseconds{kGuard}.count())),
            1);
}

// 呼んだスレッドが使った CPU 時間。
std::chrono::microseconds thread_cpu_time() {
  rusage usage{};
  EXPECT_EQ(::getrusage(RUSAGE_THREAD, &usage), 0);
  return seconds{usage.ru_utime.tv_sec + usage.ru_stime.tv_sec} +
         std::chrono::microseconds{usage.ru_utime.tv_usec +
                                   usage.ru_stime.tv_usec};
}

std::string make_pattern(std::size_t size) {
  constexpr std::size_t kPrime = 251;
  std::string data(size, '\0');
  for (std::size_t i = 0; i < size; ++i) {
    data[i] = static_cast<char>(i % kPrime);
  }
  return data;
}

TEST(TcpServerTest, ServesTwoPortsOnOneLoop) {
  EventLoop loop;
  RecordingHandler first_handler;
  RecordingHandler second_handler;
  TcpServer first(loop, make_options(), first_handler);
  TcpServer second(loop, make_options(), second_handler);
  first_handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(first.write(id, "1:" + std::string(data)),
              WriteResult::kAccepted);
    return used(data.size());
  };
  second_handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(second.write(id, "2:" + std::string(data)),
              WriteResult::kAccepted);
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

  EXPECT_THROW(create([](auto& o) { o.max_connections = 0; }),
               std::invalid_argument);
  EXPECT_THROW(create([](auto& o) { o.max_receive_buffer = 0; }),
               std::invalid_argument);
  EXPECT_THROW(create([](auto& o) { o.max_send_buffer = 0; }),
               std::invalid_argument);
  EXPECT_THROW(create([](auto& o) { o.send_timeout = {}; }),
               std::invalid_argument);
  EXPECT_THROW(create([](auto& o) { o.address = "localhost"; }),
               std::invalid_argument);

  const TcpServer server(loop, make_options(), handler);
  EXPECT_THROW(create([&](auto& o) { o.port = server.port(); }),
               std::system_error);
}

TEST(TcpServerTest, KeepsPartialDataUntilHandlerUsesIt) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    const std::size_t end = data.find('\n');
    if (end == std::string_view::npos) {
      return used(0);
    }
    EXPECT_EQ(server.write(id, data.substr(0, end + 1)),
              WriteResult::kAccepted);
    return used(end + 1);
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));

  ASSERT_TRUE(client.send("ab"));
  ASSERT_TRUE(handler.wait_received(1));
  ASSERT_TRUE(client.send("c\nde\nf"));
  EXPECT_EQ(client.receive_exactly(7), "abc\nde\n");

  ASSERT_TRUE(handler.wait_received(4));
  EXPECT_EQ(handler.received(),
            (std::vector<std::string>{"ab", "abc\nde\nf", "de\nf", "f"}));
}

TEST(TcpServerTest, HoldsNextDataWhileProcessing) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view) {
    server.set_processing(id, true);
    return used(1);
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("ab"));
  const auto id = handler.wait_received(1);
  ASSERT_TRUE(id);

  ASSERT_TRUE(client.send("c"));
  // 届いたデータの通知を処理する回を、確実に挟む
  thread.run([] {});
  thread.run([&] {
    EXPECT_EQ(handler.received().size(), 1U);
    EXPECT_EQ(server.write(*id, "1"), WriteResult::kAccepted);
    server.set_processing(*id, false);
    // この呼び出しの中からは、on_receive を呼ばない
    EXPECT_EQ(handler.received().size(), 1U);
  });

  EXPECT_EQ(client.receive_exactly(1), "1");
  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received().at(1).front(), 'b');
}

TEST(TcpServerTest, WritesLargeResponseToSlowReader) {
  constexpr std::size_t kSize = std::size_t{12} * 1024 * 1024;
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(kSize);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    // 2 回に分けても、順番どおりに届く
    const std::string_view all = response;
    EXPECT_EQ(server.write(id, all.substr(0, kSize / 2)),
              WriteResult::kAccepted);
    EXPECT_EQ(server.write(id, all.substr(kSize / 2)), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  std::string actual;
  while (actual.size() < kSize) {
    const std::string part =
        client.receive_some(std::size_t{16} * 1024).value_or("");
    ASSERT_FALSE(part.empty());
    actual += part;
  }

  EXPECT_TRUE(actual == response);
  client.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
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
  // ループを止めている間につなぎ、テストのスレッドの遅れが期限に入らない
  // ようにする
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
  const auto old_id = handler.wait_received(1);
  ASSERT_TRUE(old_id);
  const int old_fd = gone.server_fd();

  gone.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kDisconnected);

  Client next;
  ASSERT_TRUE(next.connect(server));
  ASSERT_TRUE(next.send("b"));
  const auto new_id = handler.wait_received(2);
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

TEST(TcpServerTest, ReportsDisconnectedWhenPeerClosesBeforeResponseIsWritten) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) -> ReceiveResult {
    if (data == "large") {
      EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
      return used(data.size());
    }
    if (data == "work") {
      server.set_processing(id, true);
      return used(data.size());
    }
    if (data == "used") {
      return {.used = data.size(), .partial = true};
    }
    return used(0);
  };
  const LoopThread thread(loop);
  std::size_t count = 0;
  const auto check = [&](std::string_view request,
                         const std::function<void(Client&)>& leave) {
    Client client(kSmallBuffer);
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send(request));
    ++count;
    ASSERT_TRUE(handler.wait_received(count));
    leave(client);
    EXPECT_EQ(handler.wait_closed(count), CloseReason::kDisconnected);
  };

  // "part" と "used" は、データの途中で切った場合。"used" は、残りがない
  for (const std::string_view request : {"work", "large", "part", "used"}) {
    SCOPED_TRACE(request);
    check(request, [](Client& client) { client.close(); });
    check(request, [](Client& client) { client.reset(); });
    // 送信側だけを閉じて応答を待つ相手も、切ったものとして扱う
    check(request, [](Client& client) { client.shutdown_write(); });
  }
  EXPECT_EQ(server.stats().open, 0U);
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
  thread.run([] {});
  thread.run([] {});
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
  const auto id = handler.wait_received(1);
  ASSERT_TRUE(id);

  // 切断と、渡された処理が、同じ回に届くようにする
  WriteResult result = WriteResult::kAccepted;
  bool fin_arrived = false;
  thread.run([&] {
    client.shutdown_write();
    fin_arrived = client.wait_fin_acknowledged();
    loop.post([&] { result = server.write(*id, "late"); });
  });
  thread.run([] {});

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
    const auto id = handler.wait_received(i);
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
          WriteResult::kAccepted);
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
  thread.run([] {});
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
  ASSERT_TRUE(client.send(make_pattern(std::size_t{12} * 1024 * 1024)));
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
  EXPECT_EQ(TcpServerOptions{}.drain_timeout, seconds{1});
  options.drain_timeout = kTimeout;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.finish(id, "bye"), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  const auto start = Clock::now();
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

TEST(TcpServerTest, FinishWritesLargeResponseBeforeClosing) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.finish(id, response), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  EXPECT_EQ(client.wait_end(), 0);
}

TEST(TcpServerTest, LimitsReceiveBuffer) {
  constexpr std::size_t kLimit = 1000;
  constexpr std::size_t kTotal = 5000;
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.max_receive_buffer = kLimit;
  TcpServer server(loop, options, handler);
  std::string joined;
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_LE(data.size(), kLimit);
    // いっぱいになるまで使わない
    if (data.size() < kLimit) {
      return used(0);
    }
    joined += data;
    if (joined.size() == kTotal) {
      EXPECT_EQ(server.write(id, "ok"), WriteResult::kAccepted);
    }
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  const std::string sent = make_pattern(kTotal);
  ASSERT_TRUE(client.send(sent));

  EXPECT_EQ(client.receive_exactly(2), "ok");
  thread.stop();
  EXPECT_TRUE(joined == sent);
}

TEST(TcpServerTest, RefusesWriteOverSendBufferLimit) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.max_send_buffer = 4;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, "12345"), WriteResult::kTooLarge);
    EXPECT_EQ(server.finish(id, "12345"), WriteResult::kTooLarge);
    EXPECT_EQ(server.write(id, "1234"), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  EXPECT_EQ(client.receive_exactly(4), "1234");
}

TEST(TcpServerTest, IgnoresRemainingEventOfConnectionClosedInSameBatch) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  std::vector<ConnectionId> ids;
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (data == "hello") {
      ids.push_back(id);
      return used(data.size());
    }
    // 同じ回に通知が届いている、ほかの接続と自分を閉じる
    for (const ConnectionId other : ids) {
      server.close(other);
    }
    // 閉じたあとも、戻るまでは data を読める
    EXPECT_EQ(data, "go");
    return used(data.size());
  };
  LoopThread thread(loop);
  std::vector<Client> clients(8);
  for (Client& client : clients) {
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send("hello"));
  }
  ASSERT_TRUE(handler.wait_received(clients.size()));

  // ループを止めている間に、すべての接続へ送り、同じ回に通知させる
  thread.run([&] {
    for (Client& client : clients) {
      EXPECT_TRUE(client.send("go"));
    }
  });
  thread.run([] {});

  EXPECT_EQ(handler.received().size(), clients.size() + 1);
  EXPECT_EQ(server.stats().open, 0U);
  EXPECT_TRUE(handler.closed().empty());
}

TEST(TcpServerTest, CanStopLoopFromHandler) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, "bye"), WriteResult::kAccepted);
    loop.stop();
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  EXPECT_EQ(client.receive_exactly(3), "bye");
  thread.join();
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
  const auto busy_id = handler.wait_received(2);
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
  constexpr auto kTimeout = seconds{1};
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

TEST(TcpServerTest, DoesNotRepeatUnusedDataWithoutNewData) {
  // 1 回では書ききれず、書けるという通知でも続きを進める大きさ
  const std::string response = make_pattern(std::size_t{4} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (data == "a") {
      server.set_processing(id, true);
      EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
      server.set_processing(id, false);
    }
    return used(0);
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  thread.run([] {});
  thread.run([] {});
  EXPECT_EQ(handler.received().size(), 1U);

  // 新しいデータが届くと、つなげて渡す
  ASSERT_TRUE(client.send("b"));
  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"a", "ab"}));
}

TEST(TcpServerTest, RedeliversUnusedDataAfterProcessing) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&, first = true](ConnectionId id,
                                    std::string_view data) mutable {
    if (std::exchange(first, false)) {
      server.set_processing(id, true);
      return used(0);
    }
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  const auto id = handler.wait_received(1);
  ASSERT_TRUE(id);

  thread.run([&] { server.set_processing(*id, false); });

  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"a", "a"}));
}

TEST(TcpServerTest, DeliversPipelinedDataAfterLargeResponse) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, data.front() == '1' ? response : "second"),
              WriteResult::kAccepted);
    return used(1);
  };
  const LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("12"));

  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  EXPECT_EQ(client.receive_exactly(6), "second");
}

TEST(TcpServerTest, DoesNotSpinAfterLargeResponse) {
  constexpr auto kPeriod = milliseconds{200};
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  ASSERT_TRUE(client.receive_exactly(response.size()) == response);

  // ループのスレッドが、何もない間に使った CPU 時間
  std::chrono::microseconds before{};
  std::chrono::microseconds after{};
  thread.run([&] {
    before = thread_cpu_time();
    loop.add_timer(kPeriod, [&] {
      after = thread_cpu_time();
      loop.stop();
    });
  });
  thread.join();

  EXPECT_LT(after - before, kPeriod / 2);
}

TEST(TcpServerTest, LimitsAmountWrittenAtOnce) {
  // 上限の 2 倍。届いた分を二重に数えることがあるため
  constexpr int kLimit = 2 * 256 * 1024;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  Client client;
  int written = 0;
  handler.react = [&](ConnectionId id, std::string_view data) {
    const int server_fd = client.server_fd();
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    int unacknowledged = 0;
    EXPECT_EQ(::ioctl(server_fd, TIOCOUTQ, &unacknowledged), 0);
    written = unacknowledged + client.readable_size();
    return used(data.size());
  };
  LoopThread thread(loop);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  // 書いた量を数え終わるまで、読まない
  ASSERT_TRUE(handler.wait_received(1));
  thread.run([] {});

  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  thread.stop();
  EXPECT_GT(written, 0);
  EXPECT_LE(written, kLimit);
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
  thread.run([] {});
  thread.run([] {});
  EXPECT_TRUE(handler.closed().empty());
  // 残りがない間は、on_receive を呼ばない
  EXPECT_EQ(handler.received().size(), 1U);

  ASSERT_TRUE(client.send("body"));
  EXPECT_EQ(client.receive_exactly(4), "done");
  EXPECT_EQ(client.wait_end(), 0);
  EXPECT_EQ(handler.wait_closed(), CloseReason::kShutdown);
}

TEST(TcpServerTest, ShutdownWaitsForResponseBeingSent) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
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
  thread.run([] {});
  thread.run([] {});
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
  options.idle_timeout = milliseconds{10};
  std::unique_ptr<TcpServer> server;
  thread.run(
      [&] { server = std::make_unique<TcpServer>(loop, options, handler); });
  Client client;
  ASSERT_TRUE(client.connect(*server));

  thread.run([&] { server.reset(); });

  // 受け付ける前なら RST、あとなら FIN になる
  const int error = client.wait_end();
  EXPECT_TRUE(error == 0 || error == ECONNRESET);
  // 残ったタイマーがあれば、壊れた TcpServer を触る
  thread.run([&] { loop.add_timer(milliseconds{30}, [&] { loop.stop(); }); });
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
    const auto start = Clock::now();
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

// 書いたら処理中のままにし、書き終えた知らせで次に進む。上の層の使い方と同じ。
TEST(TcpServerSentTest, NotifiesAfterHandlerReturnsAndBeforeNextData) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  // ループのスレッドだけで書く
  std::string log;
  handler.react = [&](ConnectionId id, std::string_view data) {
    log += "[";
    server.set_processing(id, true);
    // まとめて 1 回で知らせる
    EXPECT_EQ(server.write(id, data.substr(0, 1)), WriteResult::kAccepted);
    EXPECT_EQ(server.write(id, "."), WriteResult::kAccepted);
    log += "]";
    return used(1);
  };
  handler.sending = [&](ConnectionId id) {
    log += "s";
    server.set_processing(id, false);
  };
  handler.closing = [&] { log += "c"; };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("abc"));
  EXPECT_EQ(client.receive_exactly(6), "a.b.c.");
  client.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
  thread.stop();
  EXPECT_EQ(log, "[]s[]s[]sc");
}

TEST(TcpServerSentTest, NotifiesWriteFromOutsideHandler) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view) {
    server.set_processing(id, true);
    return used(1);
  };
  bool writing = false;
  handler.sending = [&](ConnectionId id) {
    EXPECT_FALSE(writing);
    server.set_processing(id, false);
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("ab"));
  // 2 回目は、知らせの中で処理中を外したので届く
  for (const std::size_t count : {1U, 2U}) {
    SCOPED_TRACE(count);
    const auto id = handler.wait_received(count);
    ASSERT_TRUE(id);
    EXPECT_EQ(handler.sent_count(), count - 1);
    Clock::time_point before;
    Clock::time_point after;
    thread.run([&] {
      writing = true;
      before = Clock::now();
      EXPECT_EQ(server.write(*id, "x"), WriteResult::kAccepted);
      after = Clock::now();
      writing = false;
    });
    const auto sent_at = handler.wait_sent(count);
    EXPECT_GE(sent_at, before);
    EXPECT_LE(sent_at, after);
  }
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"ab", "b"}));
}

TEST(TcpServerSentTest, RedeliversUnusedDataWhenProcessingEndsInNotification) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  bool first = true;
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (!std::exchange(first, false)) {
      return used(data.size());
    }
    server.set_processing(id, true);
    EXPECT_EQ(server.write(id, "x"), WriteResult::kAccepted);
    return used(0);
  };
  handler.sending = [&](ConnectionId id) { server.set_processing(id, false); };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"a", "a"}));
}

TEST(TcpServerSentTest, NotifiesWriteFromNotification) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, "1"), WriteResult::kAccepted);
    return used(data.size());
  };
  int count = 0;
  handler.sending = [&](ConnectionId id) {
    ++count;
    if (count == 1) {
      EXPECT_EQ(server.write(id, "2"), WriteResult::kAccepted);
    } else if (count == 2) {
      EXPECT_EQ(server.finish(id, ""), WriteResult::kAccepted);
    }
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  EXPECT_EQ(client.receive_exactly(2), "12");
  EXPECT_EQ(client.wait_end(), 0);
  client.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
  EXPECT_EQ(handler.sent_count(), 3U);
}

TEST(TcpServerSentTest, WaitsUntilSlowReaderTakesEverything) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(
        data == "w" ? server.write(id, response) : server.finish(id, response),
        WriteResult::kAccepted);
    return used(data.size());
  };
  LoopThread thread(loop);
  std::size_t count = 0;
  for (const std::string_view request : {"w", "f"}) {
    SCOPED_TRACE(request);
    Client client(kSmallBuffer);
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send(request));
    ASSERT_TRUE(handler.wait_received(++count));
    thread.run([] {});
    EXPECT_EQ(handler.sent_count(), count - 1);

    const auto reading = Clock::now();
    EXPECT_TRUE(client.receive_exactly(response.size()) == response);
    const auto sent_at = handler.wait_sent(count);
    EXPECT_GE(sent_at, reading);
    client.close();
    EXPECT_EQ(handler.wait_closed(count), CloseReason::kCompleted);
  }
}

TEST(TcpServerSentTest, DoesNotNotifyWhenConnectionEndsBeforeSending) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.send_timeout = milliseconds{200};
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (data == "close") {
      EXPECT_EQ(server.write(id, "x"), WriteResult::kAccepted);
      server.close(id);
    } else {
      EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    }
    return used(data.size());
  };
  {
    const LoopThread thread(loop);
    std::size_t count = 0;
    for (const auto& leave : std::vector<std::function<void(Client&)>>{
             [](Client& client) { client.close(); },
             [](Client& client) { client.reset(); },
             [](Client& client) { client.shutdown_write(); },
             // 読まずに、送信の期限が切れるのを待つ
             [](Client&) {}}) {
      SCOPED_TRACE(count);
      Client client(kSmallBuffer);
      ASSERT_TRUE(client.connect(server));
      ASSERT_TRUE(client.send("large"));
      ASSERT_TRUE(handler.wait_received(++count));
      leave(client);
      EXPECT_TRUE(handler.wait_closed(count));
    }
    Client closed;
    ASSERT_TRUE(closed.connect(server));
    ASSERT_TRUE(closed.send("close"));
    EXPECT_EQ(closed.receive_exactly(1), "x");
    EXPECT_EQ(closed.wait_end(), 0);
  }
  EXPECT_EQ(handler.sent_count(), 0U);
}

TEST(TcpServerSentTest, DoesNotNotifyWhenFinArrivedWithData) {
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
  EXPECT_EQ(handler.sent_count(), 0U);
}

TEST(TcpServerSentTest, NotifiesFinishedWriteBeforeHandlingLaterFin) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, true);
    return used(data.size());
  };
  handler.sending = [&](ConnectionId id) { server.set_processing(id, false); };
  LoopThread thread(loop);
  std::size_t count = 0;
  // 次のデータと一緒に FIN が届く場合と、FIN だけの場合
  for (const std::string_view next : {"b", ""}) {
    SCOPED_TRACE(next);
    Client client;
    ASSERT_TRUE(client.connect(server));
    // 前の接続は閉じているので、送るまで増えない
    const auto received = handler.received().size();
    ASSERT_TRUE(client.send("a"));
    const auto id = handler.wait_received(received + 1);
    ASSERT_TRUE(id);
    // タイマーの中で書くと、知らせる前に、次の回の通知を先に処理する。
    // その通知に、書いたあとの切断が届くようにする
    bool fin_arrived = false;
    thread.run([&] {
      loop.add_timer(Clock::duration::zero(), [&] {
        EXPECT_EQ(server.write(*id, "x"), WriteResult::kAccepted);
        EXPECT_TRUE(client.send(next));
        client.shutdown_write();
        fin_arrived = client.wait_fin_acknowledged();
      });
    });
    ++count;
    const auto reason = handler.wait_closed(count);
    EXPECT_TRUE(fin_arrived);
    EXPECT_EQ(reason, next.empty() ? CloseReason::kCompleted
                                   : CloseReason::kDisconnected);
    EXPECT_EQ(handler.sent_count(), count);
  }
}

}  // namespace
}  // namespace ghost::net
