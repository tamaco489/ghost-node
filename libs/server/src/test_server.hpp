#pragma once

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "ghost/db/connection.hpp"
#include "ghost/metrics/metrics.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/server/server.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"
#include "test_connection.hpp"
#include "test_gate.hpp"

// 単体テストと結合テストで使う、テストの中で動かすサーバーと、その相手側。
namespace ghost::server {

using Clock = std::chrono::steady_clock;

struct Received {
  int status = 0;
  std::string head;
  std::string body;

  [[nodiscard]] bool closes() const {
    return head.find("\r\nConnection: close\r\n") != std::string::npos;
  }
};

// 受信バッファーの大きさ。小さくすると、読むまで応答が書き終わらない。
enum class ReceiveBuffer : std::uint16_t { kDefault = 0, kSmall = 4096 };

// ブロックするソケットの相手側。待ちには期限を付ける。
class Client {
 public:
  explicit Client(
    std::uint16_t port,
    ReceiveBuffer receive_buffer = ReceiveBuffer::kDefault
  )
      : fd_(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
    if (receive_buffer != ReceiveBuffer::kDefault) {
      const int size = static_cast<int>(receive_buffer);
      ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    }
    timeval guard{};
    guard.tv_sec = kGuard.count();
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &guard, sizeof(guard));
    ::setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &guard, sizeof(guard));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(
      ::connect(
        fd_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)
      ),
      0
    );
  }
  ~Client() { close(); }

  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;
  Client(Client&&) = delete;
  Client& operator=(Client&&) = delete;

  void close() {
    if (fd_ >= 0) {
      ::close(std::exchange(fd_, -1));
    }
  }

  // RST を送って閉じる。
  void reset() {
    linger option{};
    option.l_onoff = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_LINGER, &option, sizeof(option));
    close();
  }

  // 送信側だけを閉じ、FIN がサーバー側のソケットに届くのを待つ。
  // 届かなければ false を返す。
  [[nodiscard]] bool shutdown_write() const {
    ::shutdown(fd_, SHUT_WR);
    const Clock::time_point limit = Clock::now() + kGuard;
    while (Clock::now() < limit) {
      tcp_info info{};
      socklen_t size = sizeof(info);
      if (::getsockopt(fd_, IPPROTO_TCP, TCP_INFO, &info, &size) == 0 &&
          info.tcpi_state == TCP_FIN_WAIT2) {
        return true;
      }
      std::this_thread::yield();
    }
    return false;
  }

  void send(std::string_view data) const {
    while (!data.empty()) {
      const ssize_t size = ::send(fd_, data.data(), data.size(), MSG_NOSIGNAL);
      if (size <= 0) {
        ADD_FAILURE() << "送れない";
        return;
      }
      data.remove_prefix(static_cast<std::size_t>(size));
    }
  }

  // 応答を 1 件読む。HEAD への応答では has_body を false にする。
  Received receive(bool has_body = true) {
    Received received;
    std::size_t head_end = 0;
    while ((head_end = buffer_.find("\r\n\r\n")) == std::string::npos) {
      if (!receive_some()) {
        ADD_FAILURE() << "応答が途中で終わった: " << buffer_;
        return received;
      }
    }
    received.head = buffer_.substr(0, head_end + 4);
    buffer_.erase(0, head_end + 4);
    received.status = std::stoi(received.head.substr(9, 3));

    constexpr std::string_view kLength = "\r\nContent-Length: ";
    const std::size_t length_at = received.head.find(kLength);
    if (!has_body || length_at == std::string::npos) {
      return received;
    }
    const std::size_t length =
      std::stoul(received.head.substr(length_at + kLength.size()));
    while (buffer_.size() < length) {
      if (!receive_some()) {
        ADD_FAILURE() << "本文が途中で終わった";
        return received;
      }
    }
    received.body = buffer_.substr(0, length);
    buffer_.erase(0, length);
    return received;
  }

  // 応答が届き始めるのを、読まずに待つ。
  [[nodiscard]] bool wait_readable() const {
    char byte = 0;
    return ::recv(fd_, &byte, 1, MSG_PEEK) == 1;
  }

  // 余計なデータが届かずに、相手が閉じたか。
  bool is_closed_by_peer() {
    if (!buffer_.empty()) {
      return false;
    }
    char byte = 0;
    const ssize_t size = ::recv(fd_, &byte, 1, 0);
    return size == 0 || (size < 0 && errno == ECONNRESET);
  }

 private:
  bool receive_some() {
    constexpr std::size_t kChunk = std::size_t{64} * 1024;
    std::string chunk(kChunk, '\0');
    const ssize_t size = ::recv(fd_, chunk.data(), chunk.size(), 0);
    if (size <= 0) {
      return false;
    }
    buffer_.append(chunk, 0, static_cast<std::size_t>(size));
    return true;
  }

  int fd_;
  std::string buffer_;
};

inline std::string request(
  std::string_view method,
  std::string_view path,
  std::string_view headers = ""
) {
  return std::string(method)
    .append(" ")
    .append(path)
    .append(" HTTP/1.1\r\nHost: test\r\n")
    .append(headers)
    .append("\r\n");
}

// ポートを OS に選ばせ、ワーカーを 1 本ずつにした設定。
inline ServerOptions make_options() {
  ServerOptions options;
  for (net::TcpServerOptions* port : {&options.load, &options.admin}) {
    port->address = "127.0.0.1";
    port->port = 0;
  }
  options.general_workers.threads = 1;
  options.contention_workers.threads = 1;
  options.stop_timeout = kGuard;
  return options;
}

// router のすべてのルートの一覧。既定では何も注入せず、どの項目も変えられる。
inline sim::Injection::EndpointSpecs make_endpoint_specs(
  const Server::Router& router
) {
  sim::Injection::EndpointSpecs specs;
  for (const router::RouteTable::RouteName& route : router.routes()) {
    specs[route.method + " " + route.pattern] = {
      .unit_delay_limit = sim::kMaxDelay
    };
  }
  return specs;
}

// DB のほかに、注入の一覧に入れておく外部の呼び出し先。タイムアウトも起こせる
inline constexpr std::string_view kExternalTarget = "external";

// シードを固定した乱数と、それを使う注入。
// 同じ一覧で 2 つ作ると、もう片方で、選ばれるはずの値を調べられる。
struct TestInjection {
  explicit TestInjection(const sim::Injection::EndpointSpecs& specs = {})
      : injection(
          random,
          specs,
          {{std::string(kDatabaseTarget), {}},
           {std::string(kExternalTarget),
            {.timeout = std::chrono::milliseconds{1000}}}}
        ) {}

  void change(std::string_view endpoint, const sim::EndpointChange& change) {
    EXPECT_EQ(
      injection.change_endpoint(endpoint, change), sim::ChangeResult::kChanged
    );
  }
  void change_database(const sim::TargetChange& change) {
    change_target(kDatabaseTarget, change);
  }
  void change_target(std::string_view target, const sim::TargetChange& change) {
    EXPECT_EQ(
      injection.change_target(target, change), sim::ChangeResult::kChanged
    );
  }
  sim::EndpointDecision next(
    std::string_view endpoint,
    std::int64_t units = 0
  ) {
    return injection.decide_endpoint(*injection.settings(), endpoint, units);
  }

  sim::Random random{1};
  sim::Injection injection;
};

// 別のスレッドでサーバーを動かし、壊れるときに止める。
class RunningServer {
 public:
  explicit RunningServer(
    Server::Router load = {},
    Server::Router admin = {},
    const ServerOptions& options = make_options(),
    const Server::Connect& connect = fake_connect
  )
      : injection_(make_endpoint_specs(load)),
        server_(
          options,
          std::move(load),
          std::move(admin),
          metrics_,
          injection_.injection,
          connect
        ),
        thread_([this] { server_.run(); }) {}
  ~RunningServer() { stop(); }

  RunningServer(const RunningServer&) = delete;
  RunningServer& operator=(const RunningServer&) = delete;
  RunningServer(RunningServer&&) = delete;
  RunningServer& operator=(RunningServer&&) = delete;

  Server& operator*() { return server_; }
  Server* operator->() { return &server_; }
  const Server* operator->() const { return &server_; }

  // 注入の設定を変える。
  void change(std::string_view endpoint, const sim::EndpointChange& change) {
    injection_.change(endpoint, change);
  }

  void change_database(const sim::TargetChange& change) {
    injection_.change_database(change);
  }

  void change_target(std::string_view target, const sim::TargetChange& change) {
    injection_.change_target(target, change);
  }

  // サーバーを止め、数えた値を返す。
  // 残っているリクエストが終わるまで待つので、数え終わっていないものはない。
  std::string stop_and_read_metrics() {
    stop();
    return metrics_.to_text(server_.load_connections());
  }

  // 負荷用の接続がすべて閉じるのを待つ。閉じなければ false を返す。
  [[nodiscard]] bool wait_no_connections() const {
    const Clock::time_point limit = Clock::now() + kGuard;
    while (Clock::now() < limit) {
      if (server_.load_connections().open == 0) {
        return true;
      }
      std::this_thread::yield();
    }
    return false;
  }

  // run が戻るまで待つ。
  void join() {
    if (thread_.joinable()) {
      thread_.join();
    }
  }
  void stop() {
    server_.request_stop();
    join();
  }

 private:
  metrics::Metrics metrics_;
  TestInjection injection_;
  Server server_;
  std::jthread thread_;
};

inline http::Response text(std::string body) {
  return {.body = std::move(body)};
}

inline Handler respond_with(std::string body) {
  return [body = std::move(body)](const ExchangePtr&) { return text(body); };
}

// gate を通るまでワーカーで待ってから応答する。
inline Handler wait_at(Gate& gate, WorkerGroup group = WorkerGroup::kGeneral) {
  return [&gate, group](const ExchangePtr&) {
    return on_worker(
      group,
      [&gate](db::Connection&) {
        gate.pass();
        return std::string("done");
      },
      text
    );
  };
}

}  // namespace ghost::server
