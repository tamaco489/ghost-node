#include "ghost/server/server.hpp"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <latch>
#include <map>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "test_gate.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using Clock = std::chrono::steady_clock;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr seconds kGuard{20};

constexpr std::string_view kInternalErrorBody =
    R"({"error":{"code":"internal_error","message":"internal server error"}})";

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
  explicit Client(std::uint16_t port,
                  ReceiveBuffer receive_buffer = ReceiveBuffer::kDefault)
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
    EXPECT_EQ(::connect(fd_, reinterpret_cast<const sockaddr*>(&address),
                        sizeof(address)),
              0);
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
    const auto limit = Clock::now() + kGuard;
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

  // GET を 1 回送り、応答の本文を返す。相手が閉じていたら空を返す。
  std::string try_request(std::string_view path);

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
    const auto length_at = received.head.find(kLength);
    if (!has_body || length_at == std::string::npos) {
      return received;
    }
    const auto length =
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

std::string request(std::string_view method, std::string_view path,
                    std::string_view headers = "") {
  return std::string(method)
      .append(" ")
      .append(path)
      .append(" HTTP/1.1\r\nHost: test\r\n")
      .append(headers)
      .append("\r\n");
}

std::string Client::try_request(std::string_view path) {
  const auto bytes = request("GET", path);
  if (::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL) < 0 ||
      !receive_some()) {
    return "";
  }
  return receive().body;
}

// ポートを OS に選ばせ、ワーカーを 1 本ずつにした設定。
ServerOptions make_options() {
  ServerOptions options;
  for (auto* port : {&options.load, &options.admin}) {
    port->address = "127.0.0.1";
    port->port = 0;
  }
  options.general_workers.threads = 1;
  options.contention_workers.threads = 1;
  options.stop_timeout = kGuard;
  return options;
}

// 別のスレッドでサーバーを動かし、壊れるときに止める。
class RunningServer {
 public:
  explicit RunningServer(Server::Router load = {}, Server::Router admin = {},
                         const ServerOptions& options = make_options())
      : server_(options, std::move(load), std::move(admin), metrics_),
        thread_([this] { server_.run(); }) {}
  ~RunningServer() { stop(); }

  RunningServer(const RunningServer&) = delete;
  RunningServer& operator=(const RunningServer&) = delete;
  RunningServer(RunningServer&&) = delete;
  RunningServer& operator=(RunningServer&&) = delete;

  Server& operator*() { return server_; }
  Server* operator->() { return &server_; }

  // サーバーを止め、数えた値を返す。残っているリクエストが終わるまで待つので、
  // 数え終わっていないものはない。
  std::string stop_and_read_metrics() {
    stop();
    return metrics_.to_text(server_.load_connections());
  }

  // 負荷用の接続がすべて閉じるのを待つ。閉じなければ false を返す。
  [[nodiscard]] bool wait_no_connections() const {
    const auto limit = Clock::now() + kGuard;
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
  Server server_;
  std::jthread thread_;
};

http::Response text(std::string body) { return {.body = std::move(body)}; }

Handler respond_with(std::string body) {
  return [body = std::move(body)](const ExchangePtr&) { return text(body); };
}

// gate を通るまでワーカーで待ってから応答する。
Handler wait_at(Gate& gate, WorkerGroup group = WorkerGroup::kGeneral) {
  return [&gate, group](const ExchangePtr&) {
    return on_worker(
        group,
        [&gate] {
          gate.pass();
          return std::string("done");
        },
        text);
  };
}

TEST(Server, AnswersOnBothPortsAndKeepsConnections) {
  RunningServer server;
  for (const auto port : {server->load_port(), server->admin_port()}) {
    Client client(port);
    for (int i = 0; i < 3; ++i) {
      client.send(request("GET", "/missing"));
      const auto response = client.receive();
      EXPECT_EQ(response.status, 404);
      EXPECT_NE(response.body.find("route_not_found"), std::string::npos);
      EXPECT_FALSE(response.closes());
    }
  }
}

TEST(Server, SeparatesRoutesByPort) {
  Server::Router load;
  load.add("GET", "/name", respond_with("load"));
  Server::Router admin;
  admin.add("GET", "/name", respond_with("admin"));
  admin.add("GET", "/only", respond_with("only"));
  RunningServer server(std::move(load), std::move(admin));

  Client load_client(server->load_port());
  load_client.send(request("GET", "/name") + request("GET", "/only"));
  EXPECT_EQ(load_client.receive().body, "load");
  EXPECT_EQ(load_client.receive().status, 404);
  Client admin_client(server->admin_port());
  admin_client.send(request("GET", "/name") + request("GET", "/only"));
  EXPECT_EQ(admin_client.receive().body, "admin");
  EXPECT_EQ(admin_client.receive().body, "only");
}

TEST(Server, PassesRequestParametersAndPattern) {
  Server::Router load;
  load.add("POST", "/items/{id}", [](const ExchangePtr& exchange) {
    return text(exchange->pattern + "|" + exchange->parameters.at("id") + "|" +
                exchange->request.query + "|" + exchange->request.body);
  });
  RunningServer server(std::move(load));
  Client client(server->load_port());
  client.send(request("POST", "/items/a%20b?q=1", "Content-Length: 4\r\n"));
  client.send("body");
  EXPECT_EQ(client.receive().body, "/items/{id}|a b|q=1|body");
}

TEST(Server, RunsWorkOnWorkerAndTheRestOnLoop) {
  std::thread::id handler_thread;
  std::thread::id work_thread;
  std::thread::id then_thread;
  std::thread::id timer_thread;
  Server::Router load;
  load.add("GET", "/", [&](const ExchangePtr&) {
    handler_thread = std::this_thread::get_id();
    return on_worker(
        WorkerGroup::kGeneral,
        [&] {
          work_thread = std::this_thread::get_id();
          return 1;
        },
        [&](int) {
          then_thread = std::this_thread::get_id();
          return Wait{.delay = milliseconds{1}, .next = [&] {
                        timer_thread = std::this_thread::get_id();
                        return text("ok");
                      }};
        });
  });
  RunningServer server(std::move(load));
  Client client(server->load_port());
  client.send(request("GET", "/"));
  EXPECT_EQ(client.receive().body, "ok");
  server.stop();
  EXPECT_NE(handler_thread, work_thread);
  EXPECT_EQ(handler_thread, then_thread);
  EXPECT_EQ(handler_thread, timer_thread);
}

TEST(Server, WaitsAtLeastTheDelay) {
  constexpr milliseconds kDelay{50};
  Server::Router load;
  load.add("GET", "/", [&](const ExchangePtr&) {
    return Wait{.delay = kDelay, .next = [] { return text("ok"); }};
  });
  RunningServer server(std::move(load));
  Client client(server->load_port());
  const auto start = Clock::now();
  client.send(request("GET", "/"));
  EXPECT_EQ(client.receive().body, "ok");
  EXPECT_GE(Clock::now() - start, kDelay);
}

// 応答ごとに、数十 ms の遅れが混ざらないことを確かめる。応答は 1 回で書くので、
// TCP_NODELAY がなくても通る。オプションの有無は、net のテストで確かめる。
TEST(Server, DoesNotDelayResponsesOnKeepAlive) {
  constexpr int kRequests = 100;
  Server::Router load;
  load.add("GET", "/", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral, [] { return std::string("ok"); }, text);
  });
  RunningServer server(std::move(load));
  Client client(server->load_port());
  const auto start = Clock::now();
  for (int i = 0; i < kRequests; ++i) {
    client.send(request("GET", "/"));
    ASSERT_EQ(client.receive().body, "ok");
  }
  EXPECT_LT(Clock::now() - start, kRequests * milliseconds{20});
}

TEST(Server, TurnsFailuresInto500) {
  const Next empty;
  const auto fail = []() -> Step { throw std::runtime_error("secret"); };
  Server::Router load;
  load.add("GET", "/handler", [=](const ExchangePtr&) { return fail(); });
  load.add("GET", "/unknown", [](const ExchangePtr&) -> Step { throw 1; });
  load.add("GET", "/work", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral,
        []() -> int { throw std::runtime_error("secret"); },
        [](int) { return text("unreachable"); });
  });
  load.add("GET", "/then", [=](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral, [] { return 1; }, [=](int) { return fail(); });
  });
  load.add("GET", "/timer", [=](const ExchangePtr&) {
    return Wait{.delay = milliseconds{1}, .next = fail};
  });
  // 続きの処理を渡し忘れると、応答を返す人がいなくなる
  load.add("GET", "/empty-timer", [=](const ExchangePtr&) {
    return Wait{.delay = milliseconds{1}, .next = empty};
  });
  load.add("GET", "/empty-now", [=](const ExchangePtr&) {
    return Wait{.delay = milliseconds{0}, .next = empty};
  });
  load.add("GET", "/empty-work", [](const ExchangePtr&) {
    return Offload{.group = WorkerGroup::kGeneral,
                   .work = [] { return Next{}; }};
  });
  load.add("GET", "/bad-header", [](const ExchangePtr&) {
    return http::Response{.headers = {{"X-Test", "a\r\nb"}}};
  });
  load.add("GET", "/too-large", [](const ExchangePtr&) {
    return text(std::string(kMaxSendBuffer + 1, 'x'));
  });
  load.add("GET", "/ok", respond_with("ok"));
  RunningServer server(std::move(load));

  Client client(server->load_port());
  for (const auto* path :
       {"/handler", "/unknown", "/work", "/then", "/timer", "/empty-timer",
        "/empty-now", "/empty-work", "/bad-header", "/too-large"}) {
    SCOPED_TRACE(path);
    client.send(request("GET", path));
    const auto response = client.receive();
    EXPECT_EQ(response.status, 500);
    EXPECT_EQ(response.body, kInternalErrorBody);
    EXPECT_FALSE(response.closes());
  }
  client.send(request("GET", "/ok"));
  EXPECT_EQ(client.receive().body, "ok");
}

TEST(Server, KeepsCloseRequestWhenResponseIsReplacedBy500) {
  Server::Router load;
  load.add("GET", "/bad-header", [](const ExchangePtr&) {
    return http::Response{.headers = {{"X-Test", "a\r\nb"}},
                          .keep_alive = false};
  });
  load.add("GET", "/too-large", [](const ExchangePtr&) {
    return http::Response{.body = std::string(kMaxSendBuffer + 1, 'x'),
                          .keep_alive = false};
  });
  RunningServer server(std::move(load));
  for (const auto* path : {"/bad-header", "/too-large"}) {
    SCOPED_TRACE(path);
    Client client(server->load_port());
    client.send(request("GET", path));
    const auto response = client.receive();
    EXPECT_EQ(response.status, 500);
    EXPECT_TRUE(response.closes());
    EXPECT_TRUE(client.is_closed_by_peer());
  }
}

TEST(Server, AnswersInOrderWhenManyRequestsArriveAtOnce) {
  const auto echo = [](const ExchangePtr& exchange) {
    return text(exchange->parameters.at("id"));
  };
  Server::Router load;
  load.add("GET", "/now/{id}", echo);
  load.add("GET", "/zero/{id}", [echo](const ExchangePtr& exchange) {
    return Wait{.delay = milliseconds{0},
                .next = [echo, exchange] { return echo(exchange); }};
  });
  load.add("GET", "/worker/{id}", [](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kGeneral,
        [exchange] { return exchange->parameters.at("id"); }, text);
  });
  load.add("GET", "/timer/{id}", [echo](const ExchangePtr& exchange) {
    return Wait{.delay = std::chrono::microseconds{10},
                .next = [echo, exchange] { return echo(exchange); }};
  });
  RunningServer server(std::move(load));

  constexpr int kRequests = 4000;
  // 続けて同じ種類が並ぶ所と、混ざる所の両方を作る
  const auto kind = [](int i) -> std::string {
    if (i < kRequests / 2) {
      return "/now/";
    }
    constexpr std::array<const char*, 4> kKinds = {"/now/", "/worker/",
                                                   "/zero/", "/timer/"};
    return kKinds.at(static_cast<std::size_t>(i) % kKinds.size());
  };
  std::string all;
  for (int i = 0; i < kRequests; ++i) {
    all += request("GET", kind(i) + std::to_string(i));
  }
  Client client(server->load_port());
  const std::jthread sender([&] { client.send(all); });
  for (int i = 0; i < kRequests; ++i) {
    ASSERT_EQ(client.receive().body, std::to_string(i));
  }
}

TEST(Server, OmitsBodyForHead) {
  Server::Router load;
  load.add("HEAD", "/", respond_with("12345"));
  load.add("GET", "/", respond_with("12345"));
  RunningServer server(std::move(load));
  Client client(server->load_port());
  client.send(request("HEAD", "/") + request("HEAD", "/missing") +
              request("GET", "/"));
  const auto head = client.receive(false);
  EXPECT_EQ(head.status, 200);
  EXPECT_NE(head.head.find("Content-Length: 5\r\n"), std::string::npos);
  EXPECT_EQ(client.receive(false).status, 404);
  EXPECT_EQ(client.receive().body, "12345");
}

TEST(Server, AnswersExpectContinueBeforeBody) {
  Server::Router load;
  load.add("POST", "/", [](const ExchangePtr& exchange) {
    return text(exchange->request.body);
  });
  RunningServer server(std::move(load));
  Client client(server->load_port());
  for (int i = 0; i < 2; ++i) {
    client.send(
        request("POST", "/", "Content-Length: 4\r\nExpect: 100-continue\r\n"));
    EXPECT_EQ(client.receive().status, 100);
    client.send("body");
    EXPECT_EQ(client.receive().body, "body");
  }
}

TEST(Server, ClosesAfterParseErrorOnly) {
  Server::Router load;
  load.add("GET", "/", respond_with("ok"));
  RunningServer server(std::move(load));
  Client other(server->load_port());
  Client client(server->load_port());
  client.send("GET / HTTP/1.1\r\n\r\n" + request("GET", "/"));
  const auto response = client.receive();
  EXPECT_EQ(response.status, 400);
  EXPECT_TRUE(response.closes());
  EXPECT_TRUE(client.is_closed_by_peer());

  other.send(request("GET", "/"));
  EXPECT_EQ(other.receive().body, "ok");
}

TEST(Server, ClosesWhenRequestAsks) {
  Server::Router load;
  load.add("GET", "/", respond_with("ok"));
  RunningServer server(std::move(load));
  Client client(server->load_port());
  client.send(request("GET", "/", "Connection: close\r\n"));
  EXPECT_TRUE(client.receive().closes());
  EXPECT_TRUE(client.is_closed_by_peer());
}

TEST(Server, ClosesOnlyConnectionWhoseResponseCannotBeSent) {
  auto options = make_options();
  // 500 の応答も入らない大きさ
  options.load.max_send_buffer = 10;
  RunningServer server({}, {}, options);
  Client client(server->load_port());
  client.send(request("GET", "/"));
  EXPECT_TRUE(client.is_closed_by_peer());
  Client malformed(server->load_port());
  malformed.send("\r\n\r\n");
  EXPECT_TRUE(malformed.is_closed_by_peer());

  Client admin(server->admin_port());
  admin.send(request("GET", "/"));
  EXPECT_EQ(admin.receive().status, 404);
}

TEST(Server, AppliesReceiveTimeoutToPartialRequest) {
  auto options = make_options();
  options.load.receive_timeout = milliseconds{50};
  RunningServer server({}, {}, options);
  Client client(server->load_port());
  client.send("GET / HTTP/1.1\r\n");
  EXPECT_TRUE(client.is_closed_by_peer());
}

TEST(Server, FinishesWorkAfterClientDisconnects) {
  Gate gate;
  std::latch worker_done(1);
  std::latch timer_done(1);
  std::latch timer_started(1);
  Server::Router load;
  load.add("GET", "/worker", [&](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral,
        [&] {
          gate.pass();
          return 1;
        },
        [&](int) {
          worker_done.count_down();
          return text("discarded");
        });
  });
  load.add("GET", "/timer", [&](const ExchangePtr&) {
    timer_started.count_down();
    return Wait{.delay = milliseconds{50}, .next = [&] {
                  timer_done.count_down();
                  return text("discarded");
                }};
  });
  load.add("GET", "/ok", respond_with("ok"));
  // 1 本しか受け付けないので、次の接続ができれば、前の接続は片付いている
  auto options = make_options();
  options.load.max_connections = 1;
  RunningServer server(std::move(load), {}, options);
  const GateOpener opener(gate);

  // 上限で断られた接続は、すぐに閉じられる
  const auto connect_again = [&] {
    const auto limit = Clock::now() + kGuard;
    bool answered = false;
    while (!answered && Clock::now() < limit) {
      answered = Client(server->load_port()).try_request("/ok") == "ok";
    }
    return answered;
  };
  {
    Client client(server->load_port());
    client.send(request("GET", "/worker"));
    ASSERT_TRUE(gate.wait_entered());
  }
  EXPECT_TRUE(connect_again());
  gate.open();
  worker_done.wait();
  {
    Client client(server->load_port());
    client.send(request("GET", "/timer"));
    timer_started.wait();
  }
  EXPECT_TRUE(connect_again());
  timer_done.wait();
  EXPECT_TRUE(connect_again());
}

TEST(Server, KeepsOtherGroupsRunningWhileOneIsBusy) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/busy", wait_at(gate, WorkerGroup::kContention));
  load.add("GET", "/general", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral, [] { return std::string("general"); }, text);
  });
  Server::Router admin;
  admin.add("GET", "/admin", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kAdmin, [] { return std::string("admin"); }, text);
  });
  RunningServer server(std::move(load), std::move(admin));
  const GateOpener opener(gate);
  // 1 件はワーカーで、1 件はキューで待つ
  Client busy(server->load_port());
  Client queued(server->load_port());
  busy.send(request("GET", "/busy"));
  ASSERT_TRUE(gate.wait_entered());
  queued.send(request("GET", "/busy"));

  Client general(server->load_port());
  general.send(request("GET", "/general"));
  EXPECT_EQ(general.receive().body, "general");
  Client admin_client(server->admin_port());
  admin_client.send(request("GET", "/admin"));
  EXPECT_EQ(admin_client.receive().body, "admin");

  gate.open();
  EXPECT_EQ(busy.receive().body, "done");
  EXPECT_EQ(queued.receive().body, "done");
}

TEST(Server, Returns500WhenQueueIsFull) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/", wait_at(gate));
  auto options = make_options();
  options.general_workers.max_queue = 1;
  RunningServer server(std::move(load), {}, options);
  const GateOpener opener(gate);
  Client running(server->load_port());
  running.send(request("GET", "/"));
  ASSERT_TRUE(gate.wait_entered());

  // どちらか 1 件だけがキューに入り、もう 1 件はすぐに 500 になる。1 本の
  // 接続では 1 件ずつしか処理しないので、接続を分ける
  Client first(server->load_port());
  Client second(server->load_port());
  first.send(request("GET", "/"));
  second.send(request("GET", "/"));
  std::array<int, 2> statuses{};
  {
    std::counting_semaphore<> answered{0};
    const std::jthread first_reader([&] {
      statuses[0] = first.receive().status;
      answered.release();
    });
    const std::jthread second_reader([&] {
      statuses[1] = second.receive().status;
      answered.release();
    });
    EXPECT_TRUE(answered.try_acquire_for(kGuard));
    gate.open();
  }
  std::ranges::sort(statuses);
  EXPECT_EQ(statuses, (std::array{200, 500}));
  EXPECT_EQ(running.receive().status, 200);
}

TEST(Server, ClosesConnectionsOverLimit) {
  auto options = make_options();
  options.load.max_connections = 2;
  options.admin.max_connections = 1;
  RunningServer server({}, {}, options);
  Client first(server->load_port());
  Client second(server->load_port());
  for (auto* client : {&first, &second}) {
    client->send(request("GET", "/"));
    EXPECT_EQ(client->receive().status, 404);
  }
  Client over(server->load_port());
  EXPECT_TRUE(over.is_closed_by_peer());

  // 管理用は別に数える
  Client admin(server->admin_port());
  admin.send(request("GET", "/"));
  EXPECT_EQ(admin.receive().status, 404);
}

TEST(Server, ReportsListenFailure) {
  RunningServer server;
  auto options = make_options();
  options.admin.port = server->load_port();
  metrics::Metrics metrics;
  EXPECT_THROW(Server(options, {}, {}, metrics), std::system_error);
}

TEST(ServerStop, AnswersInFlightRequestsAndClosesIdleConnections) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/worker", wait_at(gate));
  // 止め始めてから、タイマーの待ちに入る
  load.add("GET", "/timer", [&gate](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kContention,
        [&gate] {
          gate.pass();
          return std::string("done");
        },
        [](const std::string& body) {
          return Wait{.delay = milliseconds{1},
                      .next = [body] { return text(body); }};
        });
  });
  RunningServer server(std::move(load));
  const GateOpener opener(gate);
  Client idle(server->load_port());
  idle.send(request("GET", "/missing"));
  EXPECT_EQ(idle.receive().status, 404);
  Client idle_admin(server->admin_port());
  Client worker(server->load_port());
  // 続けて届いていた 2 件目は、処理しない
  worker.send(request("GET", "/worker") + request("GET", "/worker"));
  ASSERT_TRUE(gate.wait_entered());
  Client timer(server->load_port());
  timer.send(request("GET", "/timer"));
  ASSERT_TRUE(gate.wait_entered());

  // アイドルの接続が閉じれば、停止は始まっている
  server->request_stop();
  EXPECT_TRUE(idle.is_closed_by_peer());
  EXPECT_TRUE(idle_admin.is_closed_by_peer());
  gate.open();
  for (auto* client : {&worker, &timer}) {
    const auto response = client->receive();
    EXPECT_EQ(response.body, "done");
    EXPECT_TRUE(response.closes());
    EXPECT_TRUE(client->is_closed_by_peer());
    client->close();
  }
  server.join();
  EXPECT_EQ(gate.entered_count(), 2);
  EXPECT_FALSE(server->has_running_work());
}

TEST(ServerStop, WaitsForWorkOfDisconnectedClient) {
  Gate gate;
  std::atomic<bool> finished = false;
  Server::Router load;
  load.add("GET", "/", [&](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral,
        [&] {
          gate.pass();
          return 1;
        },
        [&](int) {
          return Wait{.delay = milliseconds{50}, .next = [&] {
                        finished = true;
                        return text("discarded");
                      }};
        });
  });
  RunningServer server(std::move(load));
  const GateOpener opener(gate);
  {
    Client client(server->load_port());
    client.send(request("GET", "/"));
    ASSERT_TRUE(gate.wait_entered());
  }
  server->request_stop();
  gate.open();
  server.join();
  EXPECT_TRUE(finished);
}

TEST(ServerStop, GivesUpAfterTimeoutWhileWorkerIsRunning) {
  Gate gate;
  std::atomic<int> continued = 0;
  // 3 件とも、ハンドラーまで届いたか
  std::latch arrived(3);
  Server::Router load;
  load.add("GET", "/", [&](const ExchangePtr&) {
    arrived.count_down();
    return on_worker(
        WorkerGroup::kGeneral,
        [&] {
          gate.pass();
          return 1;
        },
        [&](int) {
          ++continued;
          return text("late");
        });
  });
  load.add("GET", "/timer", [&](const ExchangePtr&) {
    arrived.count_down();
    return Wait{.delay = kGuard, .next = [&] {
                  ++continued;
                  return text("late");
                }};
  });
  auto options = make_options();
  options.stop_timeout = milliseconds{100};
  RunningServer server(std::move(load), {}, options);
  const GateOpener opener(gate);
  // 動いている処理、キューで待つ処理、タイマーを残したまま止める
  Client running(server->load_port());
  running.send(request("GET", "/"));
  ASSERT_TRUE(gate.wait_entered());
  Client queued(server->load_port());
  queued.send(request("GET", "/"));
  Client timer(server->load_port());
  timer.send(request("GET", "/timer"));
  arrived.wait();

  const auto start = Clock::now();
  server.stop();
  const auto elapsed = Clock::now() - start;
  EXPECT_GE(elapsed, options.stop_timeout);
  EXPECT_LT(elapsed, kGuard / 2);
  EXPECT_TRUE(server->has_running_work());

  // 動いている処理が終わっても、キューで待っていた処理は始まらない
  gate.open();
  const auto limit = Clock::now() + kGuard;
  while (server->has_running_work() && Clock::now() < limit) {
    std::this_thread::yield();
  }
  EXPECT_FALSE(server->has_running_work());
  EXPECT_EQ(gate.entered_count(), 1);
  EXPECT_EQ(continued, 0);
}

TEST(ServerStop, CanBeRequestedBeforeRunAndTwice) {
  metrics::Metrics metrics;
  Server server(make_options(), {}, {}, metrics);
  server.request_stop();
  server.request_stop();
  server.run();
  EXPECT_FALSE(server.has_running_work());
}

// ラベルごとの、リクエストの件数。
using Counts = std::map<std::string, int>;

Counts request_counts(const std::string& metrics) {
  constexpr std::string_view kName = "\nghost_node_http_requests_total{";
  Counts counts;
  for (auto at = metrics.find(kName); at != std::string::npos;
       at = metrics.find(kName, at + 1)) {
    const auto begin = at + kName.size();
    const auto end = metrics.find("} ", begin);
    counts[metrics.substr(begin, end - begin)] =
        std::stoi(metrics.substr(end + 2));
  }
  return counts;
}

std::string labels(std::string_view method, std::string_view endpoint,
                   int status) {
  return "method=\"" + std::string(method) + "\",endpoint=\"" +
         std::string(endpoint) + "\",status=\"" + std::to_string(status) + "\"";
}

// ラベルごとの、時間の合計。
std::map<std::string, std::chrono::duration<double>> duration_sums(
    const std::string& metrics) {
  constexpr std::string_view kName =
      "\nghost_node_http_request_duration_seconds_sum{";
  std::map<std::string, std::chrono::duration<double>> sums;
  for (auto at = metrics.find(kName); at != std::string::npos;
       at = metrics.find(kName, at + 1)) {
    const auto begin = at + kName.size();
    const auto end = metrics.find("} ", begin);
    sums[metrics.substr(begin, end - begin)] =
        std::chrono::duration<double>(std::stod(metrics.substr(end + 2)));
  }
  return sums;
}

// 相手が読むまで書き終わらない大きさの応答と、それを許す設定。
constexpr std::size_t kLargeBody = std::size_t{12} * 1024 * 1024;

Handler respond_with_large_body() {
  return [](const ExchangePtr&) { return text(std::string(kLargeBody, 'x')); };
}

ServerOptions make_large_response_options() {
  auto options = make_options();
  options.load.max_send_buffer = 2 * kLargeBody;
  return options;
}

// done が true になるまで、イベントループのタイマーで待ってから応答する。
Step wait_on_timer(const std::atomic<bool>& done) {
  if (done) {
    return text("done");
  }
  return Wait{.delay = milliseconds{1},
              .next = [&done] { return wait_on_timer(done); }};
}

TEST(ServerMetrics, CountsEachRequestOnceWithRouteAndStatus) {
  constexpr int kRequests = 5;
  Server::Router load;
  load.add("GET", "/items/{id}", respond_with("ok"));
  load.add("GET", "/worker", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral, [] { return std::string("ok"); }, text);
  });
  load.add("GET", "/throws", [](const ExchangePtr&) -> Step {
    throw std::runtime_error("secret");
  });
  // 送る前に 500 に差し替わる
  load.add("GET", "/too-large", [](const ExchangePtr&) {
    return text(std::string(kMaxSendBuffer + 1, 'x'));
  });
  Server::Router admin;
  admin.add("GET", "/items/{id}", respond_with("ok"));
  RunningServer server(std::move(load), std::move(admin));

  Client client(server->load_port());
  // 1 件ずつでも、続けて届いても、同じに数える
  std::string all;
  for (int i = 0; i < kRequests; ++i) {
    client.send(request("GET", "/items/" + std::to_string(i)));
    EXPECT_EQ(client.receive().status, 200);
    all += request("GET", "/items/x");
    all += request("GET", "/worker");
  }
  client.send(all);
  for (int i = 0; i < 2 * kRequests; ++i) {
    EXPECT_EQ(client.receive().status, 200);
  }
  for (const auto& [method, path, status] :
       std::vector<std::tuple<const char*, const char*, int>>{
           {"GET", "/throws", 500},
           {"GET", "/too-large", 500},
           {"DELETE", "/items/1", 405},
           {"PATCH", "/items/1", 405},
           {"GET", "/missing", 404},
           {"BREW", "/items/1", 501},
           {"GET", "/items/%zz", 400}}) {
    SCOPED_TRACE(path);
    client.send(request(method, path));
    EXPECT_EQ(client.receive().status, status);
    if (status == 400) {
      EXPECT_TRUE(client.is_closed_by_peer());
    }
  }
  Client malformed(server->load_port());
  malformed.send("GET / HTTP/1.1\r\n\r\n");
  EXPECT_EQ(malformed.receive().status, 400);

  // 管理用のポートの分は、パスが同じでも、解析できなくても数えない
  Client admin_client(server->admin_port());
  admin_client.send(request("GET", "/items/1") + "broken\r\n");
  EXPECT_EQ(admin_client.receive().status, 200);
  EXPECT_EQ(admin_client.receive().status, 400);

  EXPECT_EQ(server->load_connections().accepted, 2U);
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "/items/{id}", 200), 2 * kRequests},
                    {labels("GET", "/worker", 200), kRequests},
                    {labels("GET", "/throws", 500), 1},
                    {labels("GET", "/too-large", 500), 1},
                    {labels("DELETE", "/items/{id}", 405), 1},
                    {labels("other", "/items/{id}", 405), 1},
                    {labels("GET", "unmatched", 404), 1},
                    {labels("other", "unmatched", 501), 1},
                    {labels("GET", "unmatched", 400), 1},
                    {labels("other", "unmatched", 400), 1}}));
}

TEST(ServerMetrics, CountsDisconnectWhileProcessingAs499) {
  Gate gate;
  std::atomic<bool> timer_done = false;
  std::counting_semaphore<> timer_started{0};
  Server::Router load;
  load.add("GET", "/worker", wait_at(gate));
  load.add("GET", "/timer", [&](const ExchangePtr&) {
    timer_started.release();
    return wait_on_timer(timer_done);
  });
  auto options = make_options();
  options.general_workers.threads = 2;
  RunningServer server(std::move(load), {}, options);
  const GateOpener opener(gate);

  for (const auto& leave :
       {std::function<void(Client&)>([](Client& client) { client.close(); }),
        std::function<void(Client&)>([](Client& client) { client.reset(); })}) {
    Client worker(server->load_port());
    worker.send(request("GET", "/worker"));
    ASSERT_TRUE(gate.wait_entered());
    Client timer(server->load_port());
    timer.send(request("GET", "/timer"));
    ASSERT_TRUE(timer_started.try_acquire_for(kGuard));
    leave(worker);
    leave(timer);
  }
  // 切断に気づいてから、応答を返す
  ASSERT_TRUE(server.wait_no_connections());
  gate.open();
  timer_done = true;

  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "/worker", 499), 2},
                    {labels("GET", "/timer", 499), 2}}));
}

TEST(ServerMetrics, DoesNotCount499WhenClientLeavesAfterResponse) {
  Server::Router load;
  load.add("GET", "/", respond_with("ok"));
  // タイマーで書いた応答は、書き終えた知らせが、次の回の通知のあとになりうる
  load.add("GET", "/timer", [](const ExchangePtr&) {
    return Wait{.delay = std::chrono::microseconds{10},
                .next = [] { return text("ok"); }};
  });
  RunningServer server(std::move(load));
  constexpr int kRepeat = 20;
  for (int i = 0; i < kRepeat; ++i) {
    for (const auto* path : {"/", "/timer"}) {
      Client with_fin(server->load_port());
      with_fin.send(request("GET", path));
      EXPECT_EQ(with_fin.receive().body, "ok");
      with_fin.close();
      Client with_rst(server->load_port());
      with_rst.send(request("GET", path));
      EXPECT_EQ(with_rst.receive().body, "ok");
      with_rst.reset();
    }
  }
  EXPECT_TRUE(server.wait_no_connections());
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "/", 200), 2 * kRepeat},
                    {labels("GET", "/timer", 200), 2 * kRepeat}}));
}

TEST(ServerMetrics, CountsDisconnectWhileSendingAs499) {
  Server::Router load;
  load.add("GET", "/large", respond_with_large_body());
  RunningServer server(std::move(load), {}, make_large_response_options());
  for (const bool with_rst : {false, true}) {
    Client client(server->load_port(), ReceiveBuffer::kSmall);
    // 2 件目は、1 件目を書き終えないので、解析しない
    client.send(request("GET", "/large") + request("GET", "/large"));
    EXPECT_TRUE(client.wait_readable()) << "応答が届き始めない";
    if (with_rst) {
      client.reset();
    } else {
      client.close();
    }
  }
  EXPECT_TRUE(server.wait_no_connections());
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "/large", 499), 2}}));
}

TEST(ServerMetrics, Counts499WhenFinArrivesWithRequest) {
  std::atomic<int> handled = 0;
  Server::Router load;
  load.add("GET", "/", [&handled](const ExchangePtr&) {
    ++handled;
    return text("ok");
  });
  metrics::Metrics metrics;
  Server server(make_options(), std::move(load), {}, metrics);
  // リクエストと FIN が届いてから、サーバーを動かす。送信側だけを閉じて応答を
  // 待つ相手には対応しないので、2 件目からは処理しない
  Client client(server.load_port());
  client.send(request("GET", "/") + request("GET", "/") + request("GET", "/"));
  ASSERT_TRUE(client.shutdown_write());
  Client malformed(server.load_port());
  malformed.send("broken\r\n");
  ASSERT_TRUE(malformed.shutdown_write());
  {
    const std::jthread thread([&server] { server.run(); });
    const auto limit = Clock::now() + kGuard;
    while ((server.load_connections().accepted < 2 ||
            server.load_connections().open > 0) &&
           Clock::now() < limit) {
      std::this_thread::yield();
    }
    server.request_stop();
  }
  EXPECT_EQ(client.receive().body, "ok");
  EXPECT_TRUE(client.is_closed_by_peer());
  EXPECT_EQ(handled, 1);
  EXPECT_EQ(request_counts(metrics.to_text({})),
            (Counts{{labels("GET", "/", 499), 1},
                    {labels("other", "unmatched", 499), 1}}));
}

TEST(ServerMetrics, Counts499WhenServerClosesBeforeResponseIsSent) {
  Server::Router load;
  load.add("GET", "/large", respond_with_large_body());
  auto options = make_large_response_options();
  options.load.send_timeout = milliseconds{50};
  {
    RunningServer server(std::move(load), {}, options);
    Client client(server->load_port(), ReceiveBuffer::kSmall);
    client.send(request("GET", "/large"));
    EXPECT_TRUE(client.wait_readable()) << "応答が届き始めない";
    EXPECT_TRUE(server.wait_no_connections());
    EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
              (Counts{{labels("GET", "/large", 499), 1}}));
  }

  // 500 の応答も入らない大きさ。サーバーが自分から閉じる
  options.load.max_send_buffer = 10;
  RunningServer server({}, {}, options);
  Client client(server->load_port());
  client.send(request("GET", "/"));
  EXPECT_TRUE(client.is_closed_by_peer());
  Client malformed(server->load_port());
  malformed.send("broken\r\n");
  EXPECT_TRUE(malformed.is_closed_by_peer());
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "unmatched", 499), 1},
                    {labels("other", "unmatched", 499), 1}}));
}

TEST(ServerMetrics, DoesNotCountIncompleteRequest) {
  auto options = make_options();
  options.load.receive_timeout = milliseconds{50};
  RunningServer server({}, {}, options);
  Client timed_out(server->load_port());
  timed_out.send("GET / HTTP/1.1\r\n");
  EXPECT_TRUE(timed_out.is_closed_by_peer());
  Client disconnected(server->load_port());
  disconnected.send(
      request("POST", "/", "Content-Length: 4\r\nExpect: 100-continue\r\n"));
  EXPECT_EQ(disconnected.receive().status, 100);
  disconnected.close();
  EXPECT_TRUE(server.wait_no_connections());
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()), Counts{});
}

TEST(ServerMetrics, MeasuresFromFirstByteToLastByte) {
  constexpr milliseconds kDelay{50};
  Server::Router load;
  load.add("GET", "/large", respond_with_large_body());
  load.add("POST", "/body", respond_with("ok"));
  load.add("GET", "/delay", [&](const ExchangePtr&) {
    return Wait{.delay = kDelay, .next = [] { return text("ok"); }};
  });
  RunningServer server(std::move(load), {}, make_large_response_options());
  Client other(server->load_port());
  // 別の接続の応答を待って、時間を進める
  const auto pass_time = [&] {
    const auto start = Clock::now();
    other.send(request("GET", "/delay"));
    EXPECT_EQ(other.receive().status, 200);
    return Clock::now() - start;
  };

  Client slow_reader(server->load_port(), ReceiveBuffer::kSmall);
  slow_reader.send(request("GET", "/large"));
  EXPECT_TRUE(slow_reader.wait_readable()) << "応答が届き始めない";
  const auto unread = pass_time();
  EXPECT_EQ(slow_reader.receive().body.size(), kLargeBody);

  // 100 Continue が届けば、ヘッダーは読まれている。書き終えた 100 Continue を、
  // 応答と取り違えない
  Client slow_sender(server->load_port());
  slow_sender.send(request("POST", "/body",
                           "Content-Length: 4\r\nExpect: 100-continue\r\n"));
  EXPECT_EQ(slow_sender.receive().status, 100);
  const auto unsent = pass_time();
  slow_sender.send("body");
  EXPECT_EQ(slow_sender.receive().body, "ok");

  const auto metrics = server.stop_and_read_metrics();
  EXPECT_EQ(request_counts(metrics),
            (Counts{{labels("GET", "/large", 200), 1},
                    {labels("POST", "/body", 200), 1},
                    {labels("GET", "/delay", 200), 2}}));
  const auto sums = duration_sums(metrics);
  EXPECT_GE(sums.at(labels("GET", "/large", 200)), unread);
  EXPECT_GE(sums.at(labels("POST", "/body", 200)), unsent);
  EXPECT_GE(sums.at(labels("GET", "/delay", 200)), 2 * kDelay);
}

TEST(ServerMetrics, StartsNextRequestAfterPreviousResponse) {
  constexpr milliseconds kDelay{500};
  Server::Router load;
  load.add("GET", "/slow", [&](const ExchangePtr&) {
    return Wait{.delay = kDelay, .next = [] { return text("ok"); }};
  });
  load.add("GET", "/fast", respond_with("ok"));
  RunningServer server(std::move(load));
  Client client(server->load_port());
  client.send(request("GET", "/slow") + request("GET", "/fast"));
  EXPECT_EQ(client.receive().status, 200);
  EXPECT_EQ(client.receive().status, 200);

  const auto sums = duration_sums(server.stop_and_read_metrics());
  EXPECT_GE(sums.at(labels("GET", "/slow", 200)), kDelay);
  EXPECT_LT(sums.at(labels("GET", "/fast", 200)), kDelay);
}

TEST(ServerMetrics, CountsOnlyRejectedForConnectionOverLimit) {
  auto options = make_options();
  options.load.max_connections = 1;
  RunningServer server({}, {}, options);
  Client first(server->load_port());
  first.send(request("GET", "/"));
  EXPECT_EQ(first.receive().status, 404);
  for (int i = 0; i < 2; ++i) {
    EXPECT_TRUE(Client(server->load_port()).is_closed_by_peer());
  }
  Client admin(server->admin_port());
  admin.send(request("GET", "/"));
  EXPECT_EQ(admin.receive().status, 404);

  const auto connections = server->load_connections();
  EXPECT_EQ(connections.open, 1U);
  EXPECT_EQ(connections.accepted, 1U);
  EXPECT_EQ(connections.rejected, 2U);
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "unmatched", 404), 1}}));
}

TEST(ServerMetrics, CountsRequestsAnsweredWhileStopping) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/", wait_at(gate));
  RunningServer server(std::move(load));
  const GateOpener opener(gate);
  Client idle(server->load_port());
  idle.send(request("GET", "/missing"));
  EXPECT_EQ(idle.receive().status, 404);
  Client client(server->load_port());
  // 2 件目は処理しないので、数えない
  client.send(request("GET", "/") + request("GET", "/"));
  ASSERT_TRUE(gate.wait_entered());
  server->request_stop();
  // アイドルの接続が閉じれば、停止は始まっている
  EXPECT_TRUE(idle.is_closed_by_peer());
  gate.open();
  EXPECT_TRUE(client.receive().closes());
  client.close();
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "unmatched", 404), 1},
                    {labels("GET", "/", 200), 1}}));
}

}  // namespace
}  // namespace ghost::server
