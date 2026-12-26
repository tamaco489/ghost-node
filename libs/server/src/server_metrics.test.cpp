#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "ghost/server/server.hpp"
#include "test_connection.hpp"
#include "test_gate.hpp"
#include "test_metrics.hpp"
#include "test_server.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

// ラベルごとの、時間の合計。
std::map<std::string, std::chrono::duration<double>> duration_sums(
  const std::string& metrics
) {
  constexpr std::string_view kName =
    "\nghost_node_http_request_duration_seconds_sum{";
  std::map<std::string, std::chrono::duration<double>> sums;
  for (std::size_t at = metrics.find(kName); at != std::string::npos;
       at = metrics.find(kName, at + 1)) {
    const std::size_t begin = at + kName.size();
    const std::size_t end = metrics.find("} ", begin);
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
  ServerOptions options = make_options();
  options.load.max_send_buffer = 2 * kLargeBody;
  return options;
}

// done が true になるまで、イベントループのタイマーで待ってから応答する。
Step wait_on_timer(const std::atomic<bool>& done) {
  if (done) {
    return text("done");
  }
  return Wait{.delay = milliseconds{1}, .next = [&done] {
                return wait_on_timer(done);
              }};
}

TEST(ServerMetrics, CountsEachRequestOnceWithRouteAndStatus) {
  constexpr int kRequests = 5;
  Server::Router load;
  load.add("GET", "/items/{id}", respond_with("ok"));
  load.add("GET", "/worker", [](const ExchangePtr&) {
    return on_worker(
      WorkerGroup::kGeneral, [](db::Connection&) { return std::string("ok"); },
      text
    );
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
         {"GET", "/items/%zz", 400}
       }) {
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
  EXPECT_EQ(
    request_counts(server.stop_and_read_metrics()),
    (Counts{
      {labels("GET", "/items/{id}", 200), 2 * kRequests},
      {labels("GET", "/worker", 200), kRequests},
      {labels("GET", "/throws", 500), 1},
      {labels("GET", "/too-large", 500), 1},
      {labels("DELETE", "/items/{id}", 405), 1},
      {labels("other", "/items/{id}", 405), 1},
      {labels("GET", "unmatched", 404), 1},
      {labels("other", "unmatched", 501), 1},
      // 解析できないリクエストと、パスの % が壊れた GET
      {labels("other", "unmatched", 400), 2}
    })
  );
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
  ServerOptions options = make_options();
  options.general_workers.threads = 2;
  RunningServer server(std::move(load), {}, options);
  const GateOpener opener(gate);

  for (const std::function<void(Client&)>& leave :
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

  EXPECT_EQ(
    request_counts(server.stop_and_read_metrics()),
    (Counts{
      {labels("GET", "/worker", 499), 2}, {labels("GET", "/timer", 499), 2}
    })
  );
}

TEST(ServerMetrics, DoesNotCount499WhenClientLeavesAfterResponse) {
  Server::Router load;
  load.add("GET", "/", respond_with("ok"));
  // タイマーで書いた応答は、書き終えた知らせが、次の回の通知のあとになりうる
  load.add("GET", "/timer", [](const ExchangePtr&) {
    return Wait{.delay = std::chrono::microseconds{10}, .next = [] {
                  return text("ok");
                }};
  });
  RunningServer server(std::move(load));
  constexpr int kRepeat = 20;
  for (int i = 0; i < kRepeat; ++i) {
    for (const char* path : {"/", "/timer"}) {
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
  EXPECT_EQ(
    request_counts(server.stop_and_read_metrics()),
    (Counts{
      {labels("GET", "/", 200), 2 * kRepeat},
      {labels("GET", "/timer", 200), 2 * kRepeat}
    })
  );
}

TEST(ServerMetrics, CountsDisconnectWhileSendingAs499) {
  Server::Router load;
  load.add("GET", "/large", respond_with_large_body());
  RunningServer server(std::move(load), {}, make_large_response_options());
  for (void (Client::* const leave)() : {&Client::close, &Client::reset}) {
    Client client(server->load_port(), ReceiveBuffer::kSmall);
    // 2 件目は、1 件目を書き終えないので、解析しない
    client.send(request("GET", "/large") + request("GET", "/large"));
    EXPECT_TRUE(client.wait_readable()) << "応答が届き始めない";
    (client.*leave)();
  }
  EXPECT_TRUE(server.wait_no_connections());
  EXPECT_EQ(
    request_counts(server.stop_and_read_metrics()),
    (Counts{{labels("GET", "/large", 499), 2}})
  );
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
  Server server(
    make_options(), std::move(load), {}, metrics, none.injection, fake_connect
  );
  // リクエストと FIN が届いてから、サーバーを動かす。
  // 送信側だけを閉じて応答を待つ相手には対応しないので、2 件目からは処理しない
  Client client(server.load_port());
  client.send(request("GET", "/") + request("GET", "/") + request("GET", "/"));
  ASSERT_TRUE(client.shutdown_write());
  Client malformed(server.load_port());
  malformed.send("broken\r\n");
  ASSERT_TRUE(malformed.shutdown_write());
  {
    const std::jthread thread([&server] { server.run(); });
    const Clock::time_point limit = Clock::now() + kGuard;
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
  EXPECT_EQ(
    request_counts(metrics.to_text({})),
    (Counts{
      {labels("GET", "/", 499), 1}, {labels("other", "unmatched", 499), 1}
    })
  );
}

TEST(ServerMetrics, Counts499WhenServerClosesBeforeResponseIsSent) {
  Server::Router load;
  load.add("GET", "/large", respond_with_large_body());
  ServerOptions options = make_large_response_options();
  options.load.send_timeout = milliseconds{50};
  {
    RunningServer server(std::move(load), {}, options);
    Client client(server->load_port(), ReceiveBuffer::kSmall);
    client.send(request("GET", "/large"));
    EXPECT_TRUE(client.wait_readable()) << "応答が届き始めない";
    EXPECT_TRUE(server.wait_no_connections());
    EXPECT_EQ(
      request_counts(server.stop_and_read_metrics()),
      (Counts{{labels("GET", "/large", 499), 1}})
    );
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
  // 閉じるのは、その接続だけ
  Client admin(server->admin_port());
  admin.send(request("GET", "/"));
  EXPECT_EQ(admin.receive().status, 404);
  EXPECT_EQ(
    request_counts(server.stop_and_read_metrics()),
    (Counts{
      {labels("GET", "unmatched", 499), 1},
      {labels("other", "unmatched", 499), 1}
    })
  );
}

TEST(ServerMetrics, DoesNotCountIncompleteRequest) {
  ServerOptions options = make_options();
  options.load.receive_timeout = milliseconds{50};
  RunningServer server({}, {}, options);
  Client timed_out(server->load_port());
  timed_out.send("GET / HTTP/1.1\r\n");
  EXPECT_TRUE(timed_out.is_closed_by_peer());
  Client disconnected(server->load_port());
  disconnected.send(
    request("POST", "/", "Content-Length: 4\r\nExpect: 100-continue\r\n")
  );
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
    const Clock::time_point start = Clock::now();
    other.send(request("GET", "/delay"));
    EXPECT_EQ(other.receive().status, 200);
    return Clock::now() - start;
  };

  Client slow_reader(server->load_port(), ReceiveBuffer::kSmall);
  slow_reader.send(request("GET", "/large"));
  EXPECT_TRUE(slow_reader.wait_readable()) << "応答が届き始めない";
  const Clock::duration unread = pass_time();
  EXPECT_EQ(slow_reader.receive().body.size(), kLargeBody);

  // 100 Continue が届けば、ヘッダーは読まれている。
  // 書き終えた 100 Continue を、応答と取り違えない
  Client slow_sender(server->load_port());
  slow_sender.send(
    request("POST", "/body", "Content-Length: 4\r\nExpect: 100-continue\r\n")
  );
  EXPECT_EQ(slow_sender.receive().status, 100);
  const Clock::duration unsent = pass_time();
  slow_sender.send("body");
  EXPECT_EQ(slow_sender.receive().body, "ok");

  const std::string metrics = server.stop_and_read_metrics();
  EXPECT_EQ(
    request_counts(metrics), (Counts{
                               {labels("GET", "/large", 200), 1},
                               {labels("POST", "/body", 200), 1},
                               {labels("GET", "/delay", 200), 2}
                             })
  );
  const std::map<std::string, std::chrono::duration<double>> sums =
    duration_sums(metrics);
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

  const std::map<std::string, std::chrono::duration<double>> sums =
    duration_sums(server.stop_and_read_metrics());
  EXPECT_GE(sums.at(labels("GET", "/slow", 200)), kDelay);
  EXPECT_LT(sums.at(labels("GET", "/fast", 200)), kDelay);
}

TEST(ServerMetrics, CountsOnlyRejectedForConnectionOverLimit) {
  ServerOptions options = make_options();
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

  const metrics::ConnectionCounts connections = server->load_connections();
  EXPECT_EQ(connections.open, 1U);
  EXPECT_EQ(connections.accepted, 1U);
  EXPECT_EQ(connections.rejected, 2U);
  EXPECT_EQ(
    request_counts(server.stop_and_read_metrics()),
    (Counts{{labels("GET", "unmatched", 404), 1}})
  );
}

}  // namespace
}  // namespace ghost::server
