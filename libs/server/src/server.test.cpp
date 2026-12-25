#include "ghost/server/server.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <latch>
#include <map>
#include <memory>
#include <mutex>
#include <semaphore>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "ghost/db/error.hpp"
#include "test_connection.hpp"
#include "test_gate.hpp"
#include "test_server.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

constexpr std::string_view kInternalErrorBody =
    R"({"error":{"code":"internal_error","message":"internal server error"}})";

Handler respond_with(std::string body) {
  return [body = std::move(body)](const ExchangePtr&) { return text(body); };
}

// gate を通るまでワーカーで待ってから応答する。
Handler wait_at(Gate& gate, WorkerGroup group = WorkerGroup::kGeneral) {
  return [&gate, group](const ExchangePtr&) {
    return on_worker(
        group,
        [&gate](db::Connection&) {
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
        [&](db::Connection&) {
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

// ワーカーは 1 本なので、待つ処理がワーカーを持っていれば、起こす処理が
// 始まらない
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
  // キューに入るのは queueing のすぐあとで、同じループのスレッドで行う 2 つ目の
  // 処理の投入より先になる
  Client queued(server->load_port());
  queued.send(request("GET", "/queued"));
  ASSERT_TRUE(queueing.try_acquire_for(kGuard));

  first_step.open();
  ASSERT_TRUE(continuing.try_acquire_for(kGuard));
  // 投入は continuing のすぐあとに、同じループのスレッドで行う。ほかの応答が
  // 返れば、投入は終わっている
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
  TestInjection none;
  std::atomic<int> open = 0;
  EXPECT_THROW(Server(options, {}, {}, metrics, none.injection,
                      [&] { return std::make_unique<FakeConnection>(&open); }),
               std::system_error);
  EXPECT_EQ(open, 0);
}

TEST(ServerStop, AnswersInFlightRequestsAndClosesIdleConnections) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/worker", wait_at(gate));
  // 止め始めてから、タイマーの待ちに入る
  load.add("GET", "/timer", [&gate](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kContention,
        [&gate](db::Connection&) {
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
        [&](db::Connection&) {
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
        [&](db::Connection&) {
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
  TestInjection none;
  Server server(make_options(), {}, {}, metrics, none.injection, fake_connect);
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
        WorkerGroup::kGeneral,
        [](db::Connection&) { return std::string("ok"); }, text);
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
  TestInjection none(make_endpoint_specs(load));
  Server server(make_options(), std::move(load), {}, metrics, none.injection,
                fake_connect);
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

// 注入した失敗の件数。数えていなければ 0 を返す。
// 取り違えると 0 になり、件数を確かめるテストが失敗する
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
int fault_count(const std::string& metrics, const std::string& target,
                const std::string& kind) {
  const std::string name = "\nghost_node_fault_injections_total{target=\"" +
                           target + "\",kind=\"" + kind + "\"} ";
  const auto at = metrics.find(name);
  return at == std::string::npos ? 0
                                 : std::stoi(metrics.substr(at + name.size()));
}

// 注入した切断の件数。
int reset_count(const std::string& metrics) {
  return fault_count(metrics, "connection", "reset");
}

// 選ばれた遅延をループのタイマーで待ち、その長さを返す。
Step wait_and_respond(const ExchangePtr& exchange) {
  const auto delay = exchange->take_delay();
  return Wait{.delay = delay,
              .next = [delay] { return text(std::to_string(delay.count())); }};
}

TEST(ServerInjection, WaitsForSelectedDelay) {
  constexpr sim::EndpointChange kChange{.min_delay = milliseconds{1},
                                        .max_delay = milliseconds{30}};
  Server::Router load;
  load.add("GET", "/items/{id}", wait_and_respond);
  TestInjection expected(make_endpoint_specs(load));
  expected.change("GET /items/{id}", kChange);
  RunningServer server(std::move(load));
  server.change("GET /items/{id}", kChange);

  Client client(server->load_port());
  constexpr int kRequests = 10;
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    const auto delay = expected.next("GET /items/{id}").delay;
    const auto start = Clock::now();
    client.send(request("GET", "/items/" + std::to_string(i)));
    EXPECT_EQ(client.receive().body, std::to_string(delay.count()));
    EXPECT_GE(Clock::now() - start, delay);
  }
}

// 遅延が 0 なら、ハンドラーから戻ったその場で続きに進む。タイマーを挟むと、
// 同じ回に届いた別の接続のハンドラーが、続きより先に動く。
TEST(ServerInjection, ContinuesAtOnceWhenDelayIsZero) {
  std::string order;
  Server::Router load;
  load.add("GET", "/", [&order](const ExchangePtr& exchange) {
    order += 'h';
    return Wait{.delay = exchange->take_delay(), .next = [&order] {
                  order += 'n';
                  return text("ok");
                }};
  });
  metrics::Metrics metrics;
  TestInjection injection(make_endpoint_specs(load));
  Server server(make_options(), std::move(load), {}, metrics,
                injection.injection, fake_connect);
  // すべて届いてから、サーバーを動かす
  std::array<std::unique_ptr<Client>, 4> clients;
  for (auto& client : clients) {
    client = std::make_unique<Client>(server.load_port());
    client->send(request("GET", "/"));
  }
  {
    const std::jthread thread([&server] { server.run(); });
    for (auto& client : clients) {
      EXPECT_EQ(client->receive().body, "ok");
    }
    server.request_stop();
  }
  EXPECT_EQ(order, "hnhnhnhn");
}

TEST(ServerInjection, PassesDelayWithUnitsToWorker) {
  constexpr sim::EndpointChange kChange{.min_delay = milliseconds{0},
                                        .max_delay = milliseconds{1000},
                                        .delay_per_unit = milliseconds{7}};
  constexpr int kUnits = 5;
  Server::Router load;
  load.add("GET", "/", [](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kContention,
        [exchange](db::Connection&) { return exchange->take_delay(kUnits); },
        [](milliseconds delay) { return text(std::to_string(delay.count())); });
  });
  TestInjection expected(make_endpoint_specs(load));
  expected.change("GET /", kChange);
  RunningServer server(std::move(load));
  server.change("GET /", kChange);

  Client client(server->load_port());
  constexpr int kRequests = 50;
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    client.send(request("GET", "/"));
    EXPECT_EQ(client.receive().body,
              std::to_string(expected.next("GET /", kUnits).delay.count()));
  }
}

TEST(ServerInjection, AnswersOthersWhileWaiting) {
  std::latch started(1);
  Server::Router load;
  load.add("GET", "/slow", [&started](const ExchangePtr& exchange) {
    started.count_down();
    return wait_and_respond(exchange);
  });
  load.add("GET", "/fast", wait_and_respond);
  auto options = make_options();
  // 長い遅延の終わりを待たずに止める
  options.stop_timeout = milliseconds{1};
  RunningServer server(std::move(load), {}, options);
  server.change("GET /slow",
                {.min_delay = sim::kMaxDelay, .max_delay = sim::kMaxDelay});

  Client slow(server->load_port());
  slow.send(request("GET", "/slow"));
  started.wait();
  Client fast(server->load_port());
  constexpr int kRequests = 10;
  for (int i = 0; i < kRequests; ++i) {
    fast.send(request("GET", "/fast"));
    EXPECT_EQ(fast.receive().body, "0");
  }
  EXPECT_EQ(request_counts(server.stop_and_read_metrics()),
            (Counts{{labels("GET", "/fast", 200), kRequests}}));
}

TEST(ServerInjection, ResetsWithoutResponseAfterFinishingWork) {
  std::atomic<int> started = 0;
  std::atomic<int> finished = 0;
  Server::Router load;
  load.add("GET", "/", [&](const ExchangePtr&) {
    ++started;
    return on_worker(
        WorkerGroup::kGeneral, [](db::Connection&) { return 1; },
        [&](int) {
          ++finished;
          return text("ok");
        });
  });
  RunningServer server(std::move(load));
  server.change("GET /", {.reset_rate = 1.0});
  constexpr int kRequests = 5;
  for (int i = 0; i < kRequests; ++i) {
    SCOPED_TRACE(i);
    Client client(server->load_port());
    // 続けて届いた 2 件目と 3 件目は、処理しない
    client.send(request("GET", "/") + request("GET", "/") +
                request("GET", "/missing"));
    EXPECT_TRUE(client.is_closed_by_peer());
  }
  EXPECT_TRUE(server.wait_no_connections());

  server.change("GET /", {.reset_rate = 0.0});
  Client client(server->load_port());
  client.send(request("GET", "/"));
  EXPECT_EQ(client.receive().body, "ok");
  EXPECT_EQ(started, kRequests + 1);
  EXPECT_EQ(finished, kRequests + 1);
  const auto metrics = server.stop_and_read_metrics();
  EXPECT_EQ(request_counts(metrics),
            (Counts{{labels("GET", "/", 499), kRequests},
                    {labels("GET", "/", 200), 1}}));
  EXPECT_EQ(reset_count(metrics), kRequests);
}

constexpr sim::EndpointChange kHalfReset{.min_delay = milliseconds{0},
                                         .max_delay = milliseconds{1},
                                         .reset_rate = 0.5};

// path に続けて送り、切れた順番が、1 件に 1 回ずつ引いたときと同じかを
// 確かめる。1 件でも 2 回引くか、引かないと、そのあとの順番がずれる。
// 切れた数を返す。
int expect_one_draw_per_request(std::uint16_t port, TestInjection& expected,
                                const std::string& path, int status) {
  constexpr int kRequests = 40;
  int resets = 0;
  std::string actual_order;
  std::string expected_order;
  auto client = std::make_unique<Client>(port);
  for (int i = 0; i < kRequests; ++i) {
    const bool reset = expected.next("GET " + path).reset;
    expected_order += reset ? 'x' : '.';
    client->send(request("GET", path));
    if (client->wait_readable()) {
      actual_order += '.';
      EXPECT_EQ(client->receive().status, status);
    } else {
      actual_order += 'x';
      ++resets;
      client = std::make_unique<Client>(port);
    }
  }
  EXPECT_EQ(actual_order, expected_order);
  return resets;
}

TEST(ServerInjection, DrawsOncePerRequestOnEveryPath) {
  Server::Router load;
  std::map<std::string, int> statuses;
  const auto add = [&](const std::string& path, int status, Handler handler) {
    load.add("GET", path, std::move(handler));
    statuses[path] = status;
  };
  const auto fail = []() -> Step { throw std::runtime_error("x"); };
  add("/timer", 200, wait_and_respond);
  add("/without-delay", 400,
      [](const ExchangePtr&) { return http::Response{.status = 400}; });
  add("/worker", 200, [](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kGeneral,
        [exchange](db::Connection&) { return exchange->take_delay(); },
        [](milliseconds) { return text("ok"); });
  });
  add("/worker-then-timer", 200, [](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kGeneral, [](db::Connection&) { return 1; },
        [exchange](int) { return wait_and_respond(exchange); });
  });
  add("/throws", 500, [=](const ExchangePtr&) { return fail(); });
  add("/throws-after-delay", 500, [=](const ExchangePtr& exchange) {
    return Wait{.delay = exchange->take_delay(), .next = fail};
  });
  add("/worker-throws", 500, [](const ExchangePtr&) {
    return on_worker(
        WorkerGroup::kGeneral,
        [](db::Connection&) -> int { throw std::runtime_error("x"); },
        [](int) { return text("unreachable"); });
  });
  add("/worker-throws-after-delay", 500, [](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kGeneral,
        [exchange](db::Connection&) -> int {
          static_cast<void>(exchange->take_delay());
          throw std::runtime_error("x");
        },
        [](int) { return text("unreachable"); });
  });
  add("/takes-twice", 500, [](const ExchangePtr& exchange) {
    static_cast<void>(exchange->take_delay());
    return wait_and_respond(exchange);
  });
  add("/negative-units", 500, [](const ExchangePtr& exchange) {
    return Wait{.delay = exchange->take_delay(-1),
                .next = [] { return text("unreachable"); }};
  });

  TestInjection expected(make_endpoint_specs(load));
  RunningServer server(std::move(load));
  for (const auto& [path, status] : statuses) {
    expected.change("GET " + path, kHalfReset);
    server.change("GET " + path, kHalfReset);
  }
  int resets = 0;
  for (const auto& [path, status] : statuses) {
    SCOPED_TRACE(path);
    resets += expect_one_draw_per_request(server->load_port(), expected, path,
                                          status);
  }

  // 切断した件数が、2 つのメトリクスで合う
  const auto metrics = server.stop_and_read_metrics();
  int closed = 0;
  for (const auto& [label, count] : request_counts(metrics)) {
    if (label.ends_with("status=\"499\"")) {
      closed += count;
    }
  }
  EXPECT_GT(resets, 0);
  EXPECT_EQ(closed, resets);
  EXPECT_EQ(reset_count(metrics), resets);
}

TEST(ServerInjection, DrawsOncePerRequestWhenQueueIsFull) {
  Gate gate;
  std::latch queued(1);
  Server::Router load;
  load.add("GET", "/busy", wait_at(gate));
  load.add("GET", "/queued", [&](const ExchangePtr&) {
    queued.count_down();
    return on_worker(
        WorkerGroup::kGeneral, [](db::Connection&) { return 1; },
        [](int) { return text("ok"); });
  });
  load.add("GET", "/full", [](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kGeneral,
        [exchange](db::Connection&) { return exchange->take_delay(); },
        [](milliseconds) { return text("unreachable"); });
  });
  TestInjection expected(make_endpoint_specs(load));
  expected.change("GET /full", kHalfReset);
  auto options = make_options();
  options.general_workers.max_queue = 1;
  RunningServer server(std::move(load), {}, options);
  server.change("GET /full", kHalfReset);
  const GateOpener opener(gate);
  Client busy(server->load_port());
  busy.send(request("GET", "/busy"));
  ASSERT_TRUE(gate.wait_entered());
  Client waiting(server->load_port());
  waiting.send(request("GET", "/queued"));
  queued.wait();

  expect_one_draw_per_request(server->load_port(), expected, "/full", 500);
}

TEST(ServerInjection, AppliesOnlyToMatchedRequestsOnLoadPort) {
  Server::Router load;
  load.add("GET", "/items", respond_with("load"));
  Server::Router admin;
  admin.add("GET", "/items", [](const ExchangePtr& exchange) {
    return text(std::to_string(exchange->take_delay().count()));
  });
  TestInjection expected(make_endpoint_specs(load));
  expected.change("GET /items", kHalfReset);
  RunningServer server(std::move(load), std::move(admin));
  server.change("GET /items", {.min_delay = milliseconds{1},
                               .max_delay = milliseconds{1},
                               .reset_rate = 1.0});

  Client client(server->load_port());
  client.send(request("GET", "/missing") + request("DELETE", "/items") +
              "broken\r\n");
  for (const int status : {404, 405, 400}) {
    EXPECT_EQ(client.receive().status, status);
  }
  // 相手が閉じるのを待つ時間を、テストにかけない
  client.close();
  Client admin_client(server->admin_port());
  admin_client.send(request("GET", "/items") + request("GET", "/items"));
  EXPECT_EQ(admin_client.receive().body, "0");
  EXPECT_EQ(admin_client.receive().body, "0");

  // ここまでのリクエストでは、1 回も引いていない
  server.change("GET /items", kHalfReset);
  const int resets =
      expect_one_draw_per_request(server->load_port(), expected, "/items", 200);
  EXPECT_EQ(reset_count(server.stop_and_read_metrics()), resets);
}

TEST(ServerInjection, CountsResetWhenClientLeavesFirst) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/reset", wait_at(gate));
  load.add("GET", "/plain", wait_at(gate));
  auto options = make_options();
  options.general_workers.threads = 2;
  RunningServer server(std::move(load), {}, options);
  const GateOpener opener(gate);
  server.change("GET /reset", {.reset_rate = 1.0});
  for (const auto* path : {"/reset", "/plain"}) {
    Client client(server->load_port());
    client.send(request("GET", path));
    ASSERT_TRUE(gate.wait_entered());
  }
  // 切断に気づいてから、処理を終わらせる
  ASSERT_TRUE(server.wait_no_connections());
  gate.open();

  const auto metrics = server.stop_and_read_metrics();
  EXPECT_EQ(request_counts(metrics),
            (Counts{{labels("GET", "/reset", 499), 1},
                    {labels("GET", "/plain", 499), 1}}));
  EXPECT_EQ(reset_count(metrics), 1);
}

TEST(ServerInjection, ResetsRequestsFinishedWhileStopping) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/", wait_at(gate));
  RunningServer server(std::move(load));
  const GateOpener opener(gate);
  server.change("GET /", {.reset_rate = 1.0});
  Client idle(server->load_port());
  idle.send(request("GET", "/missing"));
  EXPECT_EQ(idle.receive().status, 404);
  Client client(server->load_port());
  client.send(request("GET", "/"));
  ASSERT_TRUE(gate.wait_entered());
  server->request_stop();
  // アイドルの接続が閉じれば、停止は始まっている
  EXPECT_TRUE(idle.is_closed_by_peer());
  const auto start = Clock::now();
  gate.open();
  EXPECT_TRUE(client.is_closed_by_peer());
  server.join();
  // 処理中の数が残っていると、止める期限まで待つ
  EXPECT_LT(Clock::now() - start, kGuard / 2);
  const auto metrics = server.stop_and_read_metrics();
  EXPECT_EQ(request_counts(metrics),
            (Counts{{labels("GET", "unmatched", 404), 1},
                    {labels("GET", "/", 499), 1}}));
  EXPECT_EQ(reset_count(metrics), 1);
}

TEST(ServerInjection, UsesSettingsFromStartOfRequest) {
  Gate gate;
  Server::Router load;
  load.add("GET", "/", [&gate](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kGeneral,
        [&gate, exchange](db::Connection&) {
          gate.pass();
          return exchange->take_delay();
        },
        [](milliseconds delay) { return text(std::to_string(delay.count())); });
  });
  RunningServer server(std::move(load));
  const GateOpener opener(gate);
  Client client(server->load_port());
  client.send(request("GET", "/"));
  ASSERT_TRUE(gate.wait_entered());
  server.change("GET /", {.max_delay = milliseconds{1000}, .reset_rate = 1.0});
  gate.open();
  EXPECT_EQ(client.receive().body, "0");
  client.send(request("GET", "/"));
  EXPECT_TRUE(client.is_closed_by_peer());
}

TEST(ServerInjection, CountsDatabaseErrorsOfRequestsThatTakeThem) {
  Server::Router load;
  load.add("GET", "/", [](const ExchangePtr& exchange) {
    return on_worker(
        WorkerGroup::kGeneral,
        [exchange](db::Connection&) {
          return exchange->take_database_fault().result ==
                 sim::CallResult::kSuccess;
        },
        [](bool success) {
          return http::Response{.status = success ? 200 : 500};
        });
  });
  load.add("GET", "/without-database", respond_with("ok"));
  RunningServer server(std::move(load));
  server.change_database({.fail_next = 3});
  Client client(server->load_port());
  for (const auto& [path, status] :
       {std::pair{"/", 500}, std::pair{"/without-database", 200},
        std::pair{"/", 500}}) {
    client.send(request("GET", path));
    EXPECT_EQ(client.receive().status, status);
  }
  // 応答が切断に変わっても、失敗を数える
  server.change("GET /", {.reset_rate = 1.0});
  client.send(request("GET", "/"));
  EXPECT_TRUE(client.is_closed_by_peer());

  server.change("GET /", {.reset_rate = 0.0});
  Client last(server->load_port());
  last.send(request("GET", "/"));
  EXPECT_EQ(last.receive().status, 200);
  const auto metrics = server.stop_and_read_metrics();
  EXPECT_EQ(fault_count(metrics, "database", "error"), 3);
  EXPECT_EQ(reset_count(metrics), 1);
}

TEST(ServerInjection, CountsFailedCallsByTargetAndKind) {
  Server::Router load;
  load.add("GET", "/", [](const ExchangePtr& exchange) -> Step {
    const auto call = exchange->take_call(kExternalTarget);
    const auto database = exchange->take_database_fault();
    return http::Response{.status = call.result == sim::CallResult::kSuccess &&
                                            database.result ==
                                                sim::CallResult::kSuccess
                                        ? 200
                                        : 503};
  });
  RunningServer server(std::move(load));
  server.change_target(kExternalTarget, {.fail_next = 2});
  server.change_database({.fail_next = 1});
  Client client(server->load_port());
  for (const int status : {503, 503, 200}) {
    client.send(request("GET", "/"));
    EXPECT_EQ(client.receive().status, status);
  }
  server.change_target(kExternalTarget, {.timeout_rate = 1.0});
  client.send(request("GET", "/"));
  EXPECT_EQ(client.receive().status, 503);

  const auto metrics = server.stop_and_read_metrics();
  EXPECT_EQ(fault_count(metrics, std::string(kExternalTarget), "error"), 2);
  EXPECT_EQ(fault_count(metrics, std::string(kExternalTarget), "timeout"), 1);
  EXPECT_EQ(fault_count(metrics, "database", "error"), 1);
}

TEST(ServerInjection, RejectsListWithoutDatabase) {
  metrics::Metrics metrics;
  sim::Random random;
  sim::Injection injection(random, {}, {});
  int opened = 0;
  EXPECT_THROW(Server(make_options(), {}, {}, metrics, injection,
                      [&opened] {
                        ++opened;
                        return fake_connect();
                      }),
               std::invalid_argument);
  EXPECT_EQ(opened, 0);
}

TEST(ServerInjection, RejectsLoadRouteMissingFromList) {
  Server::Router load;
  load.add("GET", "/listed", respond_with("ok"));
  TestInjection injection(make_endpoint_specs(load));
  load.add("POST", "/items/{id}", respond_with("ok"));
  metrics::Metrics metrics;
  int opened = 0;
  try {
    const Server server(make_options(), std::move(load), {}, metrics,
                        injection.injection, [&opened] {
                          ++opened;
                          return fake_connect();
                        });
    ADD_FAILURE() << "一覧にないルートがあるのに、始まった";
  } catch (const std::invalid_argument& error) {
    EXPECT_NE(std::string(error.what()).find("POST /items/{id}"),
              std::string::npos);
  }
  EXPECT_EQ(opened, 0);
}

}  // namespace
}  // namespace ghost::server
