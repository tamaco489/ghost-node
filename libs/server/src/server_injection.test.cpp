#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "ghost/server/server.hpp"
#include "test_connection.hpp"
#include "test_gate.hpp"
#include "test_metrics.hpp"
#include "test_server.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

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

// 遅延が 0 なら、ハンドラーから戻ったその場で続きに進む。
// タイマーを挟むと、同じ回に届いた別の接続のハンドラーが、続きより先に動く。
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
  TimedLatch started(1);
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
  ASSERT_TRUE(started.wait());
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

// path に続けて送り、切れた順番が、
// 1 件に 1 回ずつ引いたときと同じかを確かめる。
// 1 件でも 2 回引くか、引かないと、そのあとの順番がずれる。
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
  TimedLatch queued(1);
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
  ASSERT_TRUE(queued.wait());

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
