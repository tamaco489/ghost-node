#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>

#include "ghost/http/request_parser.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/net/event_loop.hpp"
#include "ghost/net/tcp_server.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/server/server.hpp"
#include "ghost/sim/clock.hpp"
#include "worker_pool.hpp"

namespace ghost::server {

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
  HttpServer(net::EventLoop& loop, WorkerGroups& workers,
             const net::TcpServerOptions& options, Server::Router router,
             std::function<void()> on_drained);

  [[nodiscard]] std::uint16_t port() const { return tcp_.port(); }

  // 受け付けを止め、アイドルの接続を閉じる。このあとの応答には、
  // Connection: close を付ける。
  void begin_shutdown();

  // 止め始めたあとで、接続も、処理中のリクエストも残っていないか。
  // 相手が切ったあとも進んでいる処理も、処理中に数える。
  [[nodiscard]] bool is_drained() const;

 private:
  // 応答を返すまで持ち回るもの。
  struct InFlight {
    net::ConnectionId connection;
    ExchangePtr exchange;
  };

  net::ReceiveResult on_receive(net::ConnectionId id,
                                std::string_view data) override;
  void on_close(net::ConnectionId id, net::CloseReason reason) override;

  net::ReceiveResult receive(net::ConnectionId id, std::string_view data);
  void start(net::ConnectionId id, http::Request request);

  // next を呼び、応答が決まるまで進める。例外は外に出さず、500 にする。
  void run(const InFlight& in_flight, Next next);
  // 応答が決まれば返す。待つときは、続きを登録して nullopt を返す。
  std::optional<http::Response> advance(const InFlight& in_flight, Next next);
  void offload(const InFlight& in_flight, Offload offload);

  // 1 つのリクエストにつき 1 回だけ呼ぶ。
  void complete(const InFlight& in_flight, http::Response response);
  // すべての応答がここを通る。相手がもう切れていれば、応答を捨てる。
  void send_response(const InFlight& in_flight, http::Response response);
  // 送れない応答なら、1 バイトも送らずに false を返す。
  bool try_send(const InFlight& in_flight, http::Response response);

  void close(net::ConnectionId id);
  void notify_if_drained();

  net::EventLoop& loop_;
  WorkerGroups& workers_;
  const Server::Router router_;
  const std::function<void()> on_drained_;
  const sim::SystemClock clock_;
  http::ResponseWriter writer_;
  std::unordered_map<net::ConnectionId, http::RequestParser> parsers_;
  // 応答がまだ決まっていないリクエストの数
  std::size_t in_flight_ = 0;
  bool stopping_ = false;
  net::TcpServer tcp_;
};

}  // namespace ghost::server
