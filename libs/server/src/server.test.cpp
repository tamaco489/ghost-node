#include "ghost/server/server.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <memory>
#include <semaphore>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "ghost/db/error.hpp"
#include "test_connection.hpp"
#include "test_gate.hpp"
#include "test_server.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

constexpr std::string_view kInternalErrorBody =
    R"({"error":{"code":"internal_error","message":"internal server error"}})";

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
        [&](db::Connection&) {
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

// 応答ごとに、数十 ms の遅れが混ざらないことを確かめる。
// 応答は 1 回で書くので、TCP_NODELAY がなくても通る。
// オプションの有無は、net のテストで確かめる。
TEST(Server, DoesNotDelayResponsesOnKeepAlive) {
  constexpr int kRequests = 100;
  Server::Router load;
  load.add("GET", "/", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral,
        [](db::Connection&) { return std::string("ok"); }, text);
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
        [](db::Connection&) -> int { throw std::runtime_error("secret"); },
        [](int) { return text("unreachable"); });
  });
  load.add("GET", "/then", [=](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral, [](db::Connection&) { return 1; },
        [=](int) { return fail(); });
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
                   .work = [](db::Connection&) { return Next{}; }};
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
        [exchange](db::Connection&) { return exchange->parameters.at("id"); },
        text);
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

TEST(Server, KeepsOtherGroupsRunningWhileOneIsBusy) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/busy", wait_at(gate, WorkerGroup::kContention));
  load.add("GET", "/general", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral,
        [](db::Connection&) { return std::string("general"); }, text);
  });
  Server::Router admin;
  admin.add("GET", "/admin", [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kAdmin,
        [](db::Connection&) { return std::string("admin"); }, text);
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

TEST(Server, ContinuesAdmittedRequestWhenQueueIsFull) {
  Gate first_step;
  Gate busy;
  std::binary_semaphore queueing{0};
  std::binary_semaphore continuing{0};
  Server::Router load;
  load.add("GET", "/two-steps", [&](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kContention,
        [&first_step](db::Connection&) {
          first_step.pass();
          return 0;
        },
        [&continuing](int) -> Step {
          continuing.release();
          return on_worker(
              WorkerGroup::kGeneral,
              [](db::Connection&) { return std::string("both"); }, text);
        });
  });
  load.add("GET", "/busy", wait_at(busy));
  load.add("GET", "/queued", [&queueing](const ExchangePtr&) {
    queueing.release();
    return on_worker(
        WorkerGroup::kGeneral,
        [](db::Connection&) { return std::string("queued"); }, text);
  });
  auto options = make_options();
  options.general_workers.max_queue = 1;
  RunningServer server(std::move(load), {}, options);
  const GateOpener first_step_opener(first_step);
  const GateOpener busy_opener(busy);

  Client two_steps(server->load_port());
  two_steps.send(request("GET", "/two-steps"));
  ASSERT_TRUE(first_step.wait_entered());
  Client running(server->load_port());
  running.send(request("GET", "/busy"));
  ASSERT_TRUE(busy.wait_entered());
  // キューに入るのは queueing のすぐあとで、
  // 同じループのスレッドで行う 2 つ目の処理の投入より先になる
  Client queued(server->load_port());
  queued.send(request("GET", "/queued"));
  ASSERT_TRUE(queueing.try_acquire_for(kGuard));

  first_step.open();
  ASSERT_TRUE(continuing.try_acquire_for(kGuard));
  // 投入は continuing のすぐあとに、同じループのスレッドで行う。
  // ほかの応答が返れば、投入は終わっている
  Client other(server->load_port());
  other.send(request("GET", "/missing"));
  EXPECT_EQ(other.receive().status, 404);
  busy.open();
  EXPECT_EQ(two_steps.receive().body, "both");
  EXPECT_EQ(running.receive().status, 200);
  EXPECT_EQ(queued.receive().body, "queued");
}

// ログを読むため、壊れるまで std::cerr を差し替える。サーバーより先に作る。
class CapturedLog {
 public:
  CapturedLog() : original_(std::cerr.rdbuf(captured_.rdbuf())) {}
  ~CapturedLog() { std::cerr.rdbuf(original_); }

  CapturedLog(const CapturedLog&) = delete;
  CapturedLog& operator=(const CapturedLog&) = delete;
  CapturedLog(CapturedLog&&) = delete;
  CapturedLog& operator=(CapturedLog&&) = delete;

  // サーバーを止めてから呼ぶ。
  [[nodiscard]] std::string text() const { return captured_.str(); }

 private:
  std::ostringstream captured_;
  std::streambuf* original_;
};

TEST(Server, LogsDatabaseErrorWithSqlstate) {
  const CapturedLog log;
  Server::Router load;
  const auto add = [&load](const char* path, const db::Error& error) {
    load.add("GET", path, [error](const ExchangePtr&) {
      return on_worker(
          WorkerGroup::kGeneral,
          [error](db::Connection&) -> int { throw error; },
          [](int) { return text("unreachable"); });
    });
  };
  add("/deadlock", db::Error("SQL に失敗した", "40P01", false));
  add("/lost", db::Error("接続が切れた", "", true));
  RunningServer server(std::move(load));

  Client client(server->load_port());
  for (const auto* path : {"/deadlock", "/lost"}) {
    SCOPED_TRACE(path);
    client.send(request("GET", path));
    const auto response = client.receive();
    EXPECT_EQ(response.status, 500);
    EXPECT_EQ(response.body, kInternalErrorBody);
  }
  server.stop();
  EXPECT_EQ(log.text(),
            "リクエストの処理に失敗: GET /deadlock: "
            "SQL に失敗した (SQLSTATE 40P01)\n"
            "リクエストの処理に失敗: GET /lost: "
            "接続が切れた\n");
}

TEST(Server, OpensOneConnectionPerWorkerAndClosesThemAll) {
  auto options = make_options();
  options.general_workers.threads = 3;
  options.contention_workers.threads = 2;
  std::atomic<int> open = 0;
  {
    const RunningServer server({}, {}, options, [&] {
      return std::make_unique<FakeConnection>(&open);
    });
    EXPECT_EQ(open, 6);
  }
  EXPECT_EQ(open, 0);
}

TEST(Server, ClosesOpenedConnectionsWhenConnectFails) {
  auto options = make_options();
  options.general_workers.threads = 3;
  // 待ち受けを先に始めると、使われているポートの std::system_error になる
  const RunningServer other;
  options.load.port = other->load_port();
  metrics::Metrics metrics;
  TestInjection none;
  std::atomic<int> open = 0;
  int opened = 0;
  // 一般の組の途中と、最後の 1 本で失敗させる
  for (const int limit : {2, 4}) {
    SCOPED_TRACE(limit);
    opened = 0;
    const auto connect = [&]() -> std::unique_ptr<db::Connection> {
      if (opened == limit) {
        throw db::Error("つながらない", "", true);
      }
      ++opened;
      return std::make_unique<FakeConnection>(&open);
    };
    EXPECT_THROW(Server(options, {}, {}, metrics, none.injection, connect),
                 db::Error);
    EXPECT_EQ(opened, limit);
    EXPECT_EQ(open, 0);
  }
}

TEST(Server, ReportsListenFailure) {
  RunningServer server;
  auto options = make_options();
  options.admin.port = server->load_port();
  metrics::Metrics metrics;
  TestInjection none;
  std::atomic<int> open = 0;
  EXPECT_THROW(Server(options, {}, {}, metrics, none.injection,
                      [&] { return std::make_unique<FakeConnection>(&open); }),
               std::system_error);
  EXPECT_EQ(open, 0);
}

}  // namespace
}  // namespace ghost::server
