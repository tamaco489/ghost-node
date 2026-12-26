#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "ghost/http/request_parser.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/metrics/metrics.hpp"
#include "ghost/net/event_loop.hpp"
#include "ghost/net/tcp_server.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/server/server.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/injection.hpp"
#include "worker_pool.hpp"

namespace ghost::server {

// 注入の一覧で使う、エンドポイントの名前。
[[nodiscard]] std::string endpoint_name(std::string_view method,
                                        std::string_view pattern);

// 1 つのポートの HTTP サーバー。接続ごとにリクエストを 1 件ずつ取り出し、
// ルートの処理を進めて、応答を書く。
//
// 関数はすべて、ループのスレッドか、ループが動いていないときに呼ぶ。
// ループに残した処理とワーカーが this を指すので、ループが止まり、ワーカーが
// すべて終わってから壊す。
class HttpServer final : private net::ConnectionHandler {
 public:
  // on_drained は、begin_shutdown のあとで is_drained が true になると
  // 呼ばれる。
  // metrics は nullptr でもよい。そのときは、リクエストを数えない。
  // injection も nullptr でもよい。そのときは、遅延と切断を掛けない。
  HttpServer(net::EventLoop& loop, WorkerGroups& workers,
             const net::TcpServerOptions& options, Server::Router router,
             std::function<void()> on_drained, metrics::Metrics* metrics,
             sim::Injection* injection);

  [[nodiscard]] std::uint16_t port() const { return tcp_.port(); }

  // 接続の数。どのスレッドからも読める。
  [[nodiscard]] metrics::ConnectionCounts connections() const;

  // 受け付けを止め、アイドルの接続を閉じる。このあとの応答には、
  // Connection: close を付ける。
  void begin_shutdown();

  // 止め始めたあとで、接続も、処理中のリクエストも残っていないか。
  // 相手が切ったあとも進んでいる処理も、処理中に数える。
  [[nodiscard]] bool is_drained() const;

 private:
  using TimePoint = std::chrono::steady_clock::time_point;

  // 応答を書き終えるまで持ち回るもの。
  struct InFlight {
    net::ConnectionId connection;
    ExchangePtr exchange;
    // 最初のバイトを受け取った時刻
    TimePoint received_at;
    // 最初の処理をワーカーに渡したか
    bool admitted = false;
    // 解析できなかったリクエストか。数えるときに、送られたメソッドを使わない
    bool unparsed = false;
  };

  // 引き渡したが、書き終えたかがまだ分からない応答。
  struct Sending {
    InFlight in_flight;
    int status;
  };

  struct Connection {
    http::RequestParser parser;
    // 読みかけのリクエストの、最初のバイトを受け取った時刻。
    //
    // 前のリクエストの残りと一緒に届いた分は、前の応答を書き終えたあとに
    // 受け取ったものとする。届いた時刻から測ると、前のリクエストの処理の時間が、
    // 次のリクエストのパスの時間に混ざる
    std::optional<TimePoint> received_at;
    std::optional<Sending> sending;
  };

  net::ReceiveResult on_receive(net::ConnectionId id,
                                std::string_view data) override;
  void on_sent(net::ConnectionId id, TimePoint sent_at) override;
  void on_close(net::ConnectionId id, net::CloseReason reason) override;

  net::ReceiveResult receive(net::ConnectionId id, std::string_view data);
  void start(net::ConnectionId id, http::Request request,
             TimePoint received_at);

  // next を呼び、応答が決まるまで進める。例外は外に出さず、500 にする。
  void run(const InFlight& in_flight, Next next);
  // 応答が決まれば返す。待つときは、続きを登録して nullopt を返す。
  std::optional<http::Response> advance(const InFlight& in_flight, Next next);
  void offload(const InFlight& in_flight, Offload offload);
  void suspend(const InFlight& in_flight, Suspend suspend);

  // 1 つのリクエストにつき 1 回だけ呼ぶ。
  void complete(const InFlight& in_flight, http::Response response);
  // 注入した失敗を数える。
  void count_fault(const InFlight& in_flight, std::string_view target,
                   metrics::FaultKind kind);
  // 注入した切断に当たれば接続を閉じ、当たらなければ応答を書く。
  void respond_unless_reset(const InFlight& in_flight, http::Response response);
  // 注入した切断に当たったか。
  static bool is_reset(const InFlight& in_flight);
  // 応答を書かずに接続を閉じ、注入した切断として数える。
  void reset(const InFlight& in_flight);
  // 切断に当たらなかった応答は、すべてここを通る。相手がもう切れていれば、
  // 応答を捨てる。書き終えると on_sent が呼ばれ、次のリクエストに進む。
  // どうしても送れない応答なら、接続を閉じる。
  void send_response(const InFlight& in_flight, http::Response response);
  // 送れない応答なら、1 バイトも送らずに false を返す。
  bool try_send(const InFlight& in_flight, http::Response response);

  // 1 件のリクエストを数える。どのリクエストも、次のどれか 1 つだけを通る。
  // - 応答を書き終えた (on_sent)
  // - 応答を引き渡したが、書き終える前に接続が閉じた (forget)
  // - 応答を引き渡せなかった (send_response と try_send)
  // - 注入した切断に当たり、応答を捨てた (reset)
  void count(const InFlight& in_flight, int status, TimePoint end);

  void close(net::ConnectionId id);
  // 閉じた接続の状態を捨てる。
  void forget(net::ConnectionId id);
  void notify_if_drained();

  net::EventLoop& loop_;
  WorkerGroups& workers_;
  const Server::Router router_;
  const std::function<void()> on_drained_;
  metrics::Metrics* const metrics_;
  sim::Injection* const injection_;
  const sim::SystemClock clock_;
  http::ResponseWriter writer_;
  std::unordered_map<net::ConnectionId, Connection> connections_;
  // 応答がまだ決まっていないリクエストの数
  std::size_t in_flight_ = 0;
  bool stopping_ = false;
  // 壊れたかを Wake に伝える。Wake は、この HttpServer より長く残ることがある
  const std::shared_ptr<const bool> alive_ = std::make_shared<const bool>(true);
  net::TcpServer tcp_;
};

}  // namespace ghost::server
