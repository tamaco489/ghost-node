#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include "ghost/db/connection.hpp"
#include "ghost/metrics/metrics.hpp"
#include "ghost/net/tcp_server.hpp"
#include "ghost/router/router.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::server {

inline constexpr std::uint16_t kLoadPort = 18080;
inline constexpr std::uint16_t kAdminPort = 19090;

// 上限と期限は、この値のまま使う。負荷をかけて、最適かを確かめた値ではない
inline constexpr std::size_t kMaxLoadConnections = 4096;
inline constexpr std::size_t kMaxAdminConnections = 64;
inline constexpr std::size_t kMaxReceiveBuffer = std::size_t{64} * 1024;
// 1 つの応答の大きさの上限にもなる。超える応答は、500 に変わる
inline constexpr std::size_t kMaxSendBuffer = std::size_t{4} * 1024 * 1024;
inline constexpr std::chrono::seconds kIdleTimeout{120};
inline constexpr std::chrono::seconds kReceiveTimeout{10};
inline constexpr std::chrono::seconds kSendTimeout{10};
// 止めるときに、処理中のリクエストを待つ時間
inline constexpr std::chrono::seconds kStopTimeout{5};

inline constexpr std::size_t kGeneralWorkers = 16;
inline constexpr std::size_t kContentionWorkers = 16;
inline constexpr std::size_t kAdminWorkers = 1;

[[nodiscard]] inline net::TcpServerOptions port_options(
    std::uint16_t port, std::size_t max_connections) {
  return {.address = "0.0.0.0",
          .port = port,
          .max_connections = max_connections,
          .max_receive_buffer = kMaxReceiveBuffer,
          .max_send_buffer = kMaxSendBuffer,
          .idle_timeout = kIdleTimeout,
          .receive_timeout = kReceiveTimeout,
          .send_timeout = kSendTimeout};
}

struct WorkerGroupOptions {
  // DB の接続も、同じ数だけ開く
  std::size_t threads;
  // まだ始まっていない処理の数の上限。
  // リクエストの最初の処理だけを断り、500 にする。
  // 続きの処理は受け取るので、処理中のリクエストの数まで超えることがある。
  // 相手が切ったリクエストも残るので、どちらの数も、接続の数では決まらない
  std::size_t max_queue;
};

struct ServerOptions {
  net::TcpServerOptions load = port_options(kLoadPort, kMaxLoadConnections);
  net::TcpServerOptions admin = port_options(kAdminPort, kMaxAdminConnections);
  WorkerGroupOptions general_workers = {kGeneralWorkers, kMaxLoadConnections};
  WorkerGroupOptions contention_workers = {kContentionWorkers,
                                           kMaxLoadConnections};
  WorkerGroupOptions admin_workers = {kAdminWorkers, kMaxAdminConnections};
  std::chrono::steady_clock::duration stop_timeout = kStopTimeout;
};

// 負荷用と管理用の 2 つのポートで、HTTP のリクエストを受ける。
// 1 本のスレッドのイベントループで受け、待つ処理だけをワーカーで動かす。
class Server {
 public:
  using Router = router::Router<Handler>;
  // DB の接続を 1 本開く。開けなければ例外を投げる。
  using Connect = std::function<std::unique_ptr<db::Connection>()>;

  // ワーカーの数だけ connect を呼び、
  // すべて開けてから、待ち受けとワーカーを始める。
  // 設定の誤りは std::invalid_argument、
  // 待ち受けの失敗は std::system_error を投げる。
  // connect の例外はそのまま伝える。
  // どの失敗でも、開いた接続とスレッドは残らない。
  //
  // 負荷用のポートのリクエストだけを、run を呼んだスレッドで metrics に数える。
  // metrics は、Server より長く生きている必要がある。
  // 止める期限までに応答を書き終えなかったリクエストは、数えない。
  //
  // 負荷用のルートに合ったリクエストだけに、injection の遅延と切断を掛ける。
  // エンドポイントの名前は `GET /items/{id}` のように、
  // メソッドと、登録したパスの形をつなげたもの。
  // injection の一覧には、すべての負荷用のルートと、
  // 呼び出し先の kDatabaseTarget が要る。
  // 足りなければ、connect を呼ぶ前に std::invalid_argument を投げる。
  // injection も、Server より長く生きている必要がある。
  Server(const ServerOptions& options, Router load, Router admin,
         metrics::Metrics& metrics, sim::Injection& injection,
         const Connect& connect);
  // 動いているワーカーの処理が終わるまで待つ。
  // 待たずにプロセスを終えたいときは、
  // has_running_work を確かめ、壊さずに終わる。
  ~Server();

  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  Server(Server&&) = delete;
  Server& operator=(Server&&) = delete;

  // 待ち受けているポート。
  [[nodiscard]] std::uint16_t load_port() const;
  [[nodiscard]] std::uint16_t admin_port() const;

  // 負荷用のポートの接続の数。どのスレッドからも読める。
  [[nodiscard]] metrics::ConnectionCounts load_connections() const;

  // 呼んだスレッドで動く。
  // request_stop のあと、処理中のリクエストがすべて終わるか、
  // stop_timeout がたつと戻る。
  // 1 回だけ呼べる。
  // 戻るとき (例外で抜けるときも)、まだ始まっていないワーカーの処理は捨てる。
  void run();

  // 受け付けを止め、run を終わらせる。どのスレッドからも、run の前でも呼べる。
  // 2 回目からは何もしない。
  void request_stop();

  // ワーカーの処理がまだ動いているか。run から戻ったあとに呼ぶ。
  // false なら、Server を壊すときに、処理の終わりを待つことはない。
  [[nodiscard]] bool has_running_work() const;

 private:
  class Impl;

  std::unique_ptr<Impl> impl_;
};

}  // namespace ghost::server
