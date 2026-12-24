#include "ghost/server/server.hpp"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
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
#include <latch>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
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

// ブロックするソケットの相手側。待ちには期限を付ける。
class Client {
 public:
  explicit Client(std::uint16_t port)
      : fd_(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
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
      : server_(options, std::move(load), std::move(admin)),
        thread_([this] { server_.run(); }) {}
  ~RunningServer() { stop(); }

  RunningServer(const RunningServer&) = delete;
  RunningServer& operator=(const RunningServer&) = delete;
  RunningServer(RunningServer&&) = delete;
  RunningServer& operator=(RunningServer&&) = delete;

  Server& operator*() { return server_; }
  Server* operator->() { return &server_; }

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
  EXPECT_THROW(Server(options, {}, {}), std::system_error);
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
  Server server(make_options(), {}, {});
  server.request_stop();
  server.request_stop();
  server.run();
  EXPECT_FALSE(server.has_running_work());
}

}  // namespace
}  // namespace ghost::server
