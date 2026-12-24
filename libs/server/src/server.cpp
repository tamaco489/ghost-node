#include "ghost/server/server.hpp"

#include <utility>

#include "ghost/net/event_loop.hpp"
#include "http_server.hpp"
#include "worker_pool.hpp"

namespace ghost::server {

class Server::Impl {
 public:
  Impl(const ServerOptions& options, Router load, Router admin,
       metrics::Metrics& metrics, WorkerConnections connections)
      : stop_timeout_(options.stop_timeout),
        load_(
            loop_, workers_, options.load, std::move(load),
            [this] { stop_if_drained(); }, &metrics),
        admin_(
            loop_, workers_, options.admin, std::move(admin),
            [this] { stop_if_drained(); }, nullptr),
        workers_(options, std::move(connections)) {}

  [[nodiscard]] std::uint16_t load_port() const { return load_.port(); }
  [[nodiscard]] std::uint16_t admin_port() const { return admin_.port(); }
  [[nodiscard]] metrics::ConnectionCounts load_connections() const {
    return load_.connections();
  }

  void run() {
    try {
      loop_.run();
    } catch (...) {
      workers_.request_stop();
      throw;
    }
    workers_.request_stop();
  }

  void request_stop() {
    loop_.post([this] { begin_shutdown(); });
  }

  [[nodiscard]] bool has_running_work() const {
    return workers_.has_running_job();
  }

 private:
  void begin_shutdown() {
    if (stopping_) {
      return;
    }
    stopping_ = true;
    loop_.add_timer(stop_timeout_, [this] { loop_.stop(); });
    load_.begin_shutdown();
    admin_.begin_shutdown();
  }

  void stop_if_drained() {
    if (load_.is_drained() && admin_.is_drained()) {
      loop_.stop();
    }
  }

  const std::chrono::steady_clock::duration stop_timeout_;
  bool stopping_ = false;
  net::EventLoop loop_;
  HttpServer load_;
  HttpServer admin_;
  // 最後に宣言して、最初に壊す。動いている処理は、loop_ に結果を渡す。
  // load_ と admin_ は参照だけを受け取り、ループが動くまで使わない
  WorkerGroups workers_;
};

// Impl を作ると待ち受けが始まるので、その前に接続をすべて開く
Server::Server(const ServerOptions& options, Router load, Router admin,
               metrics::Metrics& metrics, const Connect& connect)
    : impl_(std::make_unique<Impl>(options, std::move(load), std::move(admin),
                                   metrics,
                                   open_connections(options, connect))) {}
Server::~Server() = default;

std::uint16_t Server::load_port() const { return impl_->load_port(); }
std::uint16_t Server::admin_port() const { return impl_->admin_port(); }
metrics::ConnectionCounts Server::load_connections() const {
  return impl_->load_connections();
}
void Server::run() { impl_->run(); }
void Server::request_stop() { impl_->request_stop(); }
bool Server::has_running_work() const { return impl_->has_running_work(); }

}  // namespace ghost::server
