#include <pthread.h>

#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

#include "ghost/admin/metrics_handler.hpp"
#include "ghost/metrics/metrics.hpp"
#include "ghost/server/server.hpp"
#include "health.hpp"

namespace {

// 止めるシグナルをブロックする。このあとで作るスレッドにも引き継がれるので、
// スレッドを作る前に呼ぶ。
//
// コンテナの PID 1 には、ハンドラーのないシグナルが届かない。ブロックして
// あれば保留になり、sigwait で受け取れる。
// DOC: https://man7.org/linux/man-pages/man7/pid_namespaces.7.html
sigset_t block_stop_signals() {
  sigset_t signals;
  sigemptyset(&signals);
  sigaddset(&signals, SIGTERM);
  sigaddset(&signals, SIGINT);
  if (const int error = pthread_sigmask(SIG_BLOCK, &signals, nullptr)) {
    throw std::system_error(error, std::system_category(), "pthread_sigmask");
  }
  return signals;
}

// 止めるシグナルが届くまで server を動かし、終了コードを返す。
// DOC: https://pubs.opengroup.org/onlinepubs/9799919799/functions/sigwait.html
int run_until_signal(ghost::server::Server& server, const sigset_t& signals) {
  std::jthread waiter([&server, &signals] {
    int signal = 0;
    sigwait(&signals, &signal);
    server.request_stop();
  });
  int code = EXIT_SUCCESS;
  try {
    server.run();
  } catch (const std::exception& error) {
    std::cerr << "サーバーが止まった: " << error.what() << '\n';
    code = EXIT_FAILURE;
  }
  // シグナルが届く前に run が終わったときも、waiter を終わらせる。
  // ブロックしているので、プロセスは落ちず、sigwait が受け取る
  // NOLINTNEXTLINE(bugprone-bad-signal-to-kill-thread)
  pthread_kill(waiter.native_handle(), SIGTERM);
  return code;
}

}  // namespace

int main() {
  try {
    const sigset_t signals = block_stop_signals();
    ghost::metrics::Metrics metrics;
    // 管理用の処理が接続の数を読むので、ルートより先に置き場所を作る。
    // 処理が動くのは run の中だけなので、そのときには必ず入っている
    std::optional<ghost::server::Server> server;

    ghost::server::Server::Router load;
    load.add("GET", "/v1/health", ghost::app::health);
    ghost::server::Server::Router admin;
    admin.add("GET", "/metrics",
              ghost::admin::metrics_handler(
                  metrics, [&server] { return server->load_connections(); }));

    server.emplace(ghost::server::ServerOptions{}, std::move(load),
                   std::move(admin), metrics);
    const int code = run_until_signal(*server, signals);
    if (server->has_running_work()) {
      // 期限までに終わらなかった処理を打ち切る。server を壊すと、
      // ワーカーのスレッドの join で待ち続ける
      std::_Exit(code);
    }
    return code;
  } catch (const std::exception& error) {
    std::cerr << "サーバーを始められない: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
}
