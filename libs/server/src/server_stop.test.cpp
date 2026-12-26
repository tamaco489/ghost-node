#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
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
        return Wait{.delay = milliseconds{1}, .next = [body] {
                      return text(body);
                    }};
      }
    );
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
  for (Client* client : {&worker, &timer}) {
    const Received response = client->receive();
    EXPECT_EQ(response.body, "done");
    EXPECT_TRUE(response.closes());
    EXPECT_TRUE(client->is_closed_by_peer());
    client->close();
  }
  server.join();
  EXPECT_EQ(gate.entered_count(), 2);
  EXPECT_FALSE(server->has_running_work());
  EXPECT_EQ(
    request_counts(server.stop_and_read_metrics()),
    (Counts{
      {labels("GET", "unmatched", 404), 1},
      {labels("GET", "/worker", 200), 1},
      {labels("GET", "/timer", 200), 1}
    })
  );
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
      }
    );
  });
  RunningServer server(std::move(load));
  const GateOpener opener(gate);
  {
    Client client(server->load_port());
    client.send(request("GET", "/"));
    ASSERT_TRUE(gate.wait_entered());
  }
  // 切断に気づいてから止める
  ASSERT_TRUE(server.wait_no_connections());
  server->request_stop();
  gate.open();
  server.join();
  EXPECT_TRUE(finished);
}

TEST(ServerStop, GivesUpAfterTimeoutWhileWorkerIsRunning) {
  Gate gate;
  std::atomic<int> continued = 0;
  // 3 件とも、ハンドラーまで届いたか
  TimedLatch arrived(3);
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
      }
    );
  });
  load.add("GET", "/timer", [&](const ExchangePtr&) {
    arrived.count_down();
    return Wait{.delay = kGuard, .next = [&] {
                  ++continued;
                  return text("late");
                }};
  });
  ServerOptions options = make_options();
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
  ASSERT_TRUE(arrived.wait());

  const Clock::time_point start = Clock::now();
  server.stop();
  const Clock::duration elapsed = Clock::now() - start;
  EXPECT_GE(elapsed, options.stop_timeout);
  EXPECT_LT(elapsed, kGuard / 2);
  EXPECT_TRUE(server->has_running_work());

  // 動いている処理が終わっても、キューで待っていた処理は始まらない
  gate.open();
  const Clock::time_point limit = Clock::now() + kGuard;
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

}  // namespace
}  // namespace ghost::server
