#pragma once

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "ghost/net/event_loop.hpp"
#include "ghost/net/tcp_server.hpp"
#include "unique_fd.hpp"

// TcpServer のテストで使う、動かすループと、その上の層と、相手側。
namespace ghost::net {

using Clock = std::chrono::steady_clock;

// 待ちが終わらないときに、テストを失敗させるまでの時間
inline constexpr auto kGuard = std::chrono::seconds{20};
// テストの中では来ない期限
inline constexpr auto kNever = std::chrono::seconds{60};
// 相手側の受信バッファーの大きさ。小さくすると、読むまで応答が書き終わらない。
inline constexpr int kSmallBuffer = 4096;
// 1 回では送りきれない大きさ
inline constexpr std::size_t kLargeSize = std::size_t{12} * 1024 * 1024;

inline TcpServerOptions make_options() {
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
inline ReceiveResult used(std::size_t size) {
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
    if (!changed_.wait_for(lock, kGuard, [&] {
          return received_.size() >= count;
        })) {
      ADD_FAILURE() << "on_receive が呼ばれない";
      return std::nullopt;
    }
    return received_.at(count - 1).first;
  }

  // count 回目の on_close を待ち、その理由を返す。
  std::optional<CloseReason> wait_closed(std::size_t count = 1) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait_for(lock, kGuard, [&] {
          return closed_.size() >= count;
        })) {
      ADD_FAILURE() << "on_close が呼ばれない";
      return std::nullopt;
    }
    return closed_.at(count - 1).reason;
  }

  std::vector<std::string> received() {
    const std::scoped_lock lock(mutex_);
    std::vector<std::string> data;
    data.reserve(received_.size());
    for (const std::pair<ConnectionId, std::string>& entry : received_) {
      data.push_back(entry.second);
    }
    return data;
  }

  // count 回目の on_sent を待ち、書き終えた時刻を返す。
  Clock::time_point wait_sent(std::size_t count = 1) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait_for(lock, kGuard, [&] {
          return sent_.size() >= count;
        })) {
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

  // ループに何もしない処理を渡し、動くまで待つ。
  // 先に届いた通知を処理させるために使う。
  void wait_turn() {
    run([] {});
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
    return ::connect(
             fd_.get(), reinterpret_cast<const sockaddr*>(&address),
             sizeof(address)
           ) == 0;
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
      const std::optional<std::string> part =
        receive_some(std::min(kChunk, size - data.size()));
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
    const Clock::time_point start = Clock::now();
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
      ::getsockname(fd_.get(), reinterpret_cast<sockaddr*>(&mine), &size), 0
    );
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

inline std::string make_pattern(std::size_t size) {
  constexpr std::size_t kPrime = 251;
  std::string data(size, '\0');
  for (std::size_t i = 0; i < size; ++i) {
    data[i] = static_cast<char>(i % kPrime);
  }
  return data;
}

// 相手の離れ方。
struct Leaving {
  std::string_view name;
  void (*leave)(Client&);
};

inline constexpr std::array<Leaving, 3> kLeavings = {
  {{"close", [](Client& client) { client.close(); }},
   {"reset", [](Client& client) { client.reset(); }},
   // 送信側だけを閉じて応答を待つ相手も、切ったものとして扱う
   {"shutdown_write", [](Client& client) { client.shutdown_write(); }}}
};

}  // namespace ghost::net
