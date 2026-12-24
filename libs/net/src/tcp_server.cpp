#include "ghost/net/tcp_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "event_loop_impl.hpp"
#include "unique_fd.hpp"

namespace ghost::net {
namespace {

using Duration = EventLoop::Clock::duration;

// 1 回に読む量、書く量、受け付ける数の上限。1 つの相手にかかりきりにならない
// ようにする。残りは、レベルトリガーなので次の回に続ける
constexpr std::size_t kReadChunk = std::size_t{64} * 1024;
constexpr std::size_t kWriteChunk = std::size_t{256} * 1024;
constexpr int kMaxAcceptsPerEvent = 64;

// fd などが足りないときに、受け付けを止める時間
constexpr Duration kAcceptPause = std::chrono::milliseconds{100};

[[noreturn]] void throw_errno(const char* what) {
  throw std::system_error(errno, std::system_category(), what);
}

void validate(const TcpServerOptions& options) {
  if (options.max_connections == 0 || options.max_receive_buffer == 0 ||
      options.max_send_buffer == 0) {
    throw std::invalid_argument("上限は 0 より大きくする");
  }
  if (std::min({options.idle_timeout, options.receive_timeout,
                options.send_timeout, options.drain_timeout}) <=
      Duration::zero()) {
    throw std::invalid_argument("期限は 0 より大きくする");
  }
}

void enable_option(const UniqueFd& fd, int level, int name) {
  const int on = 1;
  if (::setsockopt(fd.get(), level, name, &on, sizeof(on)) != 0) {
    throw_errno("setsockopt");
  }
}

UniqueFd listen_on(const TcpServerOptions& options) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(options.port);
  if (::inet_pton(AF_INET, options.address.c_str(), &address.sin_addr) != 1) {
    throw std::invalid_argument("IPv4 のアドレスではない");
  }

  UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!fd) {
    throw_errno("socket");
  }
  // 再起動のときに、前の接続の TIME_WAIT が残っていても待ち受けられるようにする
  enable_option(fd, SOL_SOCKET, SO_REUSEADDR);
  if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&address),
             sizeof(address)) != 0) {
    throw_errno("bind");
  }
  if (::listen(fd.get(), SOMAXCONN) != 0) {
    throw_errno("listen");
  }
  return fd;
}

std::uint16_t local_port(const UniqueFd& fd) {
  sockaddr_in address{};
  socklen_t size = sizeof(address);
  if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&address), &size) !=
      0) {
    throw_errno("getsockname");
  }
  return ntohs(address.sin_port);
}

// 接続の今の段階。段階ごとに 1 つの期限を持つ。
enum class Phase : std::uint8_t {
  kNone,
  kIdle,
  kReceiving,
  kProcessing,
  kSending,
  // 送信側を閉じ、相手が閉じるのを待っている
  kDraining,
};

struct Connection {
  // received の先頭から、上の層がまだ使っていない部分
  [[nodiscard]] std::string_view pending() const {
    return std::string_view(received).substr(consumed);
  }
  [[nodiscard]] std::size_t unsent_size() const { return unsent.size() - sent; }
  [[nodiscard]] bool is_open() const { return static_cast<bool>(fd); }

  [[nodiscard]] Phase current_phase() const {
    if (write_shut) {
      return Phase::kDraining;
    }
    if (unsent_size() > 0) {
      return Phase::kSending;
    }
    if (processing) {
      return Phase::kProcessing;
    }
    return partial || !pending().empty() ? Phase::kReceiving : Phase::kIdle;
  }

  // 閉じたら空にする。番号の表から外したあとも、今の回が終わるまで残る
  UniqueFd fd;
  WatchId watch{};
  std::uint32_t interest = 0;

  std::string received;
  std::size_t consumed = 0;
  std::string unsent;
  std::size_t sent = 0;
  // 送信待ちがなくなった時刻。on_sent で知らせたら空にする
  std::optional<EventLoop::Clock::time_point> sent_at;

  Phase phase = Phase::kNone;
  TimerId deadline;
  // 受信の期限を数え始めた時刻。途中で送信に移っても、延ばさないために持つ
  std::optional<EventLoop::Clock::time_point> receive_start;
  // あとで advance を呼ぶタイマー
  TimerId advance;

  bool processing = false;
  // 上の層が、データの途中だと答えた
  bool partial = false;
  // on_receive に渡すものがある。同じデータを続けて渡さないために持つ
  bool deliverable = false;
  // on_receive を呼んでいる途中
  bool delivering = false;
  // on_sent を呼んでいる途中
  bool notifying = false;
  // 書き終えたら送信側を閉じる
  bool finishing = false;
  bool write_shut = false;
  bool send_failed = false;
  // 相手が閉じたあとに読んだデータがある。その応答は、間に合っていない
  bool read_after_fin = false;
};

ConnectionId id_of(const Connection& connection) {
  return ConnectionId{static_cast<std::uint64_t>(connection.watch)};
}

}  // namespace

class TcpServer::Impl final : public IoHandler {
 public:
  Impl(EventLoop::Impl& loop, const TcpServerOptions& options,
       ConnectionHandler& handler)
      : loop_(loop),
        options_(options),
        handler_(handler),
        listener_(listen_on(options)),
        port_(local_port(listener_)),
        chunk_(kReadChunk) {
    listener_watch_ = loop_.watch(listener_, EPOLLIN, *this);
  }

  ~Impl() override {
    stop_accepting();
    while (!connections_.empty()) {
      close_connection(*connections_.begin()->second);
    }
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;

  [[nodiscard]] std::uint16_t port() const { return port_; }

  [[nodiscard]] TcpServerStats stats() const {
    return {.open = open_.load(std::memory_order_relaxed),
            .accepted = accepted_.load(std::memory_order_relaxed),
            .rejected = rejected_.load(std::memory_order_relaxed),
            .accept_paused = accept_paused_.load(std::memory_order_relaxed)};
  }

  void on_io(WatchId id, std::uint32_t events) override {
    if (id == listener_watch_) {
      accept_connections();
    } else if (Connection* connection = find(id)) {
      handle_connection(*connection, events);
    }
  }

  void set_processing(ConnectionId id, bool processing) {
    Connection* connection = find(id);
    if (connection == nullptr || connection->finishing) {
      return;
    }
    const bool finished = connection->processing && !processing;
    connection->processing = processing;
    // on_receive の途中なら、戻ったあとに deliver が続きを決める
    if (finished && !connection->delivering && !connection->pending().empty()) {
      connection->deliverable = true;
      // on_sent の途中なら、戻ったあとに必ず deliver に進む
      if (!connection->notifying) {
        schedule_advance(*connection);
      }
    }
    settle(*connection);
  }

  WriteResult write(ConnectionId id, std::string_view data) {
    Connection* connection = find(id);
    if (connection == nullptr) {
      return WriteResult::kNotOpen;
    }
    const WriteResult result = send_or_store(*connection, data);
    if (result == WriteResult::kAccepted) {
      settle(*connection);
    }
    return result;
  }

  WriteResult finish(ConnectionId id, std::string_view data) {
    Connection* connection = find(id);
    if (connection == nullptr) {
      return WriteResult::kNotOpen;
    }
    const WriteResult result = send_or_store(*connection, data);
    if (result == WriteResult::kAccepted) {
      connection->finishing = true;
      connection->processing = false;
      connection->partial = false;
      // on_receive に渡したデータを指していることがあるので、消さずに
      // 使い終えたことにする
      connection->consumed = connection->received.size();
      settle(*connection);
    }
    return result;
  }

  void close(ConnectionId id) {
    if (Connection* connection = find(id)) {
      close_connection(*connection);
    }
  }

  void begin_shutdown() {
    shutting_down_ = true;
    stop_accepting();
    for (const auto& [id, connection] : connections_) {
      settle(*connection);
    }
  }

 private:
  Connection* find(WatchId id) {
    const auto found = connections_.find(id);
    return found == connections_.end() ? nullptr : found->second.get();
  }
  Connection* find(ConnectionId id) {
    return find(WatchId{static_cast<std::uint64_t>(id)});
  }

  void stop_accepting() {
    loop_.cancel_timer(accept_resume_);
    if (listener_) {
      loop_.unwatch(listener_, listener_watch_);
      listener_.reset();
    }
  }

  // DOC: https://man7.org/linux/man-pages/man2/accept4.2.html
  void accept_connections() {
    for (int i = 0; i < kMaxAcceptsPerEvent; ++i) {
      UniqueFd fd(::accept4(listener_.get(), nullptr, nullptr,
                            SOCK_NONBLOCK | SOCK_CLOEXEC));
      if (fd) {
        add_connection(std::move(fd));
        continue;
      }
      switch (errno) {
        case EAGAIN:
          return;
        // この接続だけの失敗なので、次の接続に進む
        case EINTR:
        case ECONNABORTED:
        case EPERM:
        case ENETDOWN:
        case EPROTO:
        case ENOPROTOOPT:
        case EHOSTDOWN:
        case ENONET:
        case EHOSTUNREACH:
        case EOPNOTSUPP:
        case ENETUNREACH:
          continue;
        // EMFILE、ENFILE、ENOBUFS、ENOMEM など。接続が待ち行列に残り、
        // レベルトリガーの通知が続くので、しばらく監視を外す
        default:
          pause_accepting();
          return;
      }
    }
  }

  void pause_accepting() {
    accept_paused_.fetch_add(1, std::memory_order_relaxed);
    loop_.rewatch(listener_, listener_watch_, 0);
    accept_resume_ = loop_.add_timer(kAcceptPause, [this] {
      loop_.rewatch(listener_, listener_watch_, EPOLLIN);
    });
  }

  void add_connection(UniqueFd fd) {
    if (connections_.size() >= options_.max_connections) {
      rejected_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    enable_option(fd, IPPROTO_TCP, TCP_NODELAY);

    auto connection = std::make_shared<Connection>();
    connection->fd = std::move(fd);
    connection->interest = EPOLLIN | EPOLLRDHUP;
    connection->watch =
        loop_.watch(connection->fd, connection->interest, *this);
    Connection& added = *connection;
    connections_.emplace(added.watch, std::move(connection));
    accepted_.fetch_add(1, std::memory_order_relaxed);
    open_.fetch_add(1, std::memory_order_relaxed);
    settle(added);
  }

  void handle_connection(Connection& connection, std::uint32_t events) {
    // 前の回までに書き終えた分を先に知らせる。このあとで切断に気づいても、
    // 書き終える前に切れたことにはならない
    notify_sent(connection);
    if (!connection.is_open()) {
      return;
    }
    // 書く前に読む。相手が切ったことを、応答を書き終える前に知るため
    if ((events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR)) != 0 &&
        !receive(connection, events)) {
      peer_closed(connection);
      return;
    }
    if ((events & EPOLLOUT) != 0 && !flush(connection)) {
      close_and_notify(connection, CloseReason::kDisconnected);
      return;
    }
    deliver(connection);
    settle(connection);
  }

  // 1 回だけ読む。相手が切っていたら false を返す。
  bool receive(Connection& connection, std::uint32_t events) {
    // バッファーがいっぱいで EPOLLIN を外しているので、届いたのは切断だけ
    if ((connection.interest & EPOLLIN) == 0) {
      return false;
    }
    std::size_t room = chunk_.size();
    if (!connection.finishing) {
      connection.received.erase(0, connection.consumed);
      connection.consumed = 0;
      room = std::min(room,
                      options_.max_receive_buffer - connection.received.size());
    }
    ssize_t size = 0;
    do {
      size = ::recv(connection.fd.get(), chunk_.data(), room, 0);
    } while (size < 0 && errno == EINTR);

    if (size < 0) {
      return errno == EAGAIN && (events & (EPOLLHUP | EPOLLERR)) == 0;
    }
    if (size == 0) {
      return false;
    }
    if (!connection.finishing) {
      if (connection.current_phase() == Phase::kIdle) {
        connection.receive_start = EventLoop::Clock::now();
      }
      connection.deliverable = true;
      connection.received.append(chunk_.data(), static_cast<std::size_t>(size));
      connection.read_after_fin |= (events & EPOLLRDHUP) != 0;
    }
    return true;
  }

  void peer_closed(Connection& connection) {
    const bool unanswered =
        connection.processing || connection.unsent_size() > 0 ||
        connection.partial || !connection.pending().empty() ||
        connection.read_after_fin || connection.send_failed;
    close_and_notify(connection, unanswered ? CloseReason::kDisconnected
                                            : CloseReason::kCompleted);
  }

  // 書き終えた分があれば知らせる。
  void notify_sent(Connection& connection) {
    // 書く前に FIN を受けていれば、間に合っていない。このあとの通知で閉じる。
    // 送信側だけを閉じて応答を待つ相手には、わざと対応しない。続けて届いた
    // リクエストがあっても、上の層は知らせを待ったままなので、次に進まない
    if (!connection.sent_at || connection.read_after_fin) {
      return;
    }
    const auto sent_at = *connection.sent_at;
    connection.sent_at.reset();
    connection.notifying = true;
    handler_.on_sent(id_of(connection), sent_at);
    connection.notifying = false;
  }

  // 書き終えた分を知らせ、次のデータを渡せる間、上の層に渡す。
  void deliver(Connection& connection) {
    notify_sent(connection);
    while (connection.deliverable && connection.is_open() &&
           !connection.finishing && !connection.send_failed &&
           connection.current_phase() == Phase::kReceiving) {
      const std::string_view data = connection.pending();
      connection.deliverable = false;
      connection.delivering = true;
      const ReceiveResult result = handler_.on_receive(id_of(connection), data);
      connection.delivering = false;
      if (result.used > data.size()) {
        throw std::logic_error("on_receive が、渡した量より多く使った");
      }
      if (!connection.is_open()) {
        return;
      }
      // 中で finish を呼んだら、もう渡すものはない
      if (!connection.finishing) {
        use_received(connection, result);
      }
      notify_sent(connection);
    }
  }

  static void use_received(Connection& connection,
                           const ReceiveResult& result) {
    connection.consumed += result.used;
    connection.deliverable = result.used > 0 && !connection.pending().empty();
    const bool completed =
        !result.partial && (result.used > 0 || connection.partial);
    connection.partial = result.partial;
    if (completed) {
      // 次のデータの期限は、ここから数え直す
      connection.phase = Phase::kNone;
      connection.receive_start.reset();
    }
  }

  WriteResult send_or_store(Connection& connection, std::string_view data) {
    if (connection.finishing || connection.send_failed) {
      return WriteResult::kNotOpen;
    }
    if (data.size() > options_.max_send_buffer - connection.unsent_size()) {
      return WriteResult::kTooLarge;
    }
    connection.sent_at.reset();
    std::size_t sent = 0;
    if (connection.unsent_size() == 0 &&
        !send_some(connection.fd, data, sent)) {
      // 上の層の呼び出しの途中なので、閉じるのも知らせるのもあとにする
      connection.send_failed = true;
      schedule_advance(connection);
      return WriteResult::kAccepted;
    }
    connection.unsent.erase(0, connection.sent);
    connection.sent = 0;
    connection.unsent.append(data.substr(sent));
    if (connection.unsent_size() == 0) {
      connection.sent_at = EventLoop::Clock::now();
      // on_receive の途中なら、戻ったあとに deliver が知らせる
      if (!connection.delivering) {
        schedule_advance(connection);
      }
    }
    return WriteResult::kAccepted;
  }

  // 覚えておいた分の続きを書く。続けられなければ false を返す。
  static bool flush(Connection& connection) {
    std::size_t sent = 0;
    if (!send_some(connection.fd,
                   std::string_view(connection.unsent).substr(connection.sent),
                   sent)) {
      return false;
    }
    connection.sent += sent;
    if (connection.unsent_size() == 0) {
      connection.unsent.clear();
      connection.sent = 0;
      connection.sent_at = EventLoop::Clock::now();
    }
    return true;
  }

  // 今書ける分を kWriteChunk まで書き、書いた量を sent に入れる。残りは、
  // 書けるという通知を待って続ける。
  // 続けられなければ false を返す。
  static bool send_some(const UniqueFd& fd, std::string_view data,
                        std::size_t& sent) {
    data = data.substr(0, kWriteChunk);
    while (sent < data.size()) {
      // DOC: https://man7.org/linux/man-pages/man2/send.2.html
      const ssize_t size = ::send(fd.get(), data.data() + sent,
                                  data.size() - sent, MSG_NOSIGNAL);
      if (size >= 0) {
        sent += static_cast<std::size_t>(size);
      } else if (errno == EAGAIN) {
        return true;
      } else if (errno != EINTR) {
        return false;
      }
    }
    return true;
  }

  // 接続の状態が変わったあとに呼び、監視する通知と期限を合わせる。
  void settle(Connection& connection) {
    // on_receive か on_sent の途中なら、戻ったあとにまとめて合わせる
    if (!connection.is_open() || connection.delivering ||
        connection.notifying) {
      return;
    }
    if (connection.finishing && !connection.write_shut &&
        !connection.send_failed && connection.unsent_size() == 0) {
      // 相手がもう切っていれば失敗するが、epoll の通知で閉じる
      ::shutdown(connection.fd.get(), SHUT_WR);
      connection.write_shut = true;
    }
    update_interest(connection);
    update_deadline(connection);
    if (shutting_down_ && connection.phase == Phase::kIdle) {
      schedule_advance(connection);
    }
  }

  void update_interest(Connection& connection) {
    std::uint32_t interest = EPOLLRDHUP;
    if (connection.finishing ||
        connection.pending().size() < options_.max_receive_buffer) {
      interest |= EPOLLIN;
    }
    if (connection.unsent_size() > 0) {
      interest |= EPOLLOUT;
    }
    if (interest != connection.interest) {
      loop_.rewatch(connection.fd, connection.watch, interest);
      connection.interest = interest;
    }
  }

  void update_deadline(Connection& connection) {
    const Phase phase = connection.current_phase();
    if (phase == connection.phase) {
      return;
    }
    connection.phase = phase;
    loop_.cancel_timer(connection.deadline);
    if (phase == Phase::kProcessing) {
      connection.receive_start.reset();
      return;
    }
    Duration delay = timeout_of(phase);
    if (phase == Phase::kReceiving) {
      const auto now = EventLoop::Clock::now();
      delay -= now - connection.receive_start.value_or(now);
      connection.receive_start = connection.receive_start.value_or(now);
    }
    connection.deadline = loop_.add_timer(delay, [this, id = connection.watch] {
      if (Connection* expired = find(id)) {
        close_and_notify(*expired, reason_of(expired->phase));
      }
    });
  }

  [[nodiscard]] Duration timeout_of(Phase phase) const {
    switch (phase) {
      case Phase::kReceiving:
        return options_.receive_timeout;
      case Phase::kSending:
        return options_.send_timeout;
      case Phase::kDraining:
        return options_.drain_timeout;
      default:
        return options_.idle_timeout;
    }
  }

  static CloseReason reason_of(Phase phase) {
    switch (phase) {
      case Phase::kReceiving:
        return CloseReason::kReceiveTimeout;
      case Phase::kSending:
        return CloseReason::kSendTimeout;
      case Phase::kDraining:
        return CloseReason::kCompleted;
      default:
        return CloseReason::kIdleTimeout;
    }
  }

  // 上の層の呼び出しから戻ったあとに、続きを進める。
  void schedule_advance(Connection& connection) {
    loop_.cancel_timer(connection.advance);
    connection.advance =
        loop_.add_timer(Duration::zero(), [this, id = connection.watch] {
          if (Connection* found = find(id)) {
            advance(*found);
          }
        });
  }

  void advance(Connection& connection) {
    if (connection.send_failed) {
      close_and_notify(connection, CloseReason::kDisconnected);
      return;
    }
    deliver(connection);
    if (connection.is_open() && shutting_down_ &&
        connection.current_phase() == Phase::kIdle) {
      close_and_notify(connection, CloseReason::kShutdown);
      return;
    }
    settle(connection);
  }

  void close_and_notify(Connection& connection, CloseReason reason) {
    // 書き終えた直後に、ほかの期限が切れたとき
    notify_sent(connection);
    if (!connection.is_open()) {
      return;
    }
    const ConnectionId id = id_of(connection);
    close_connection(connection);
    handler_.on_close(id, reason);
  }

  // fd はすぐに閉じる。connection は、呼び出し元がまだ使うので、
  // 今の回が終わってから解放する。
  void close_connection(Connection& connection) {
    loop_.cancel_timer(connection.deadline);
    loop_.cancel_timer(connection.advance);
    loop_.unwatch(connection.fd, connection.watch);
    connection.fd.reset();
    open_.fetch_sub(1, std::memory_order_relaxed);
    auto node = connections_.extract(connection.watch);
    loop_.release_later(std::move(node.mapped()));
  }

  EventLoop::Impl& loop_;
  const TcpServerOptions options_;
  ConnectionHandler& handler_;

  UniqueFd listener_;
  const std::uint16_t port_;
  WatchId listener_watch_{};
  TimerId accept_resume_;
  bool shutting_down_ = false;

  std::unordered_map<WatchId, std::shared_ptr<Connection>> connections_;
  // recv の読み込み先。すべての接続で使い回す
  std::vector<char> chunk_;

  // 書くのはループのスレッドだけ。ほかのスレッドから読めるように atomic にする
  std::atomic<std::uint64_t> open_ = 0;
  std::atomic<std::uint64_t> accepted_ = 0;
  std::atomic<std::uint64_t> rejected_ = 0;
  std::atomic<std::uint64_t> accept_paused_ = 0;
};

TcpServer::TcpServer(EventLoop& loop, const TcpServerOptions& options,
                     ConnectionHandler& handler) {
  validate(options);
  impl_ = std::make_unique<Impl>(*loop.impl_, options, handler);
}
TcpServer::~TcpServer() = default;

std::uint16_t TcpServer::port() const { return impl_->port(); }
TcpServerStats TcpServer::stats() const { return impl_->stats(); }
void TcpServer::set_processing(ConnectionId id, bool processing) {
  impl_->set_processing(id, processing);
}
WriteResult TcpServer::write(ConnectionId id, std::string_view data) {
  return impl_->write(id, data);
}
WriteResult TcpServer::finish(ConnectionId id, std::string_view data) {
  return impl_->finish(id, data);
}
void TcpServer::close(ConnectionId id) { impl_->close(id); }
void TcpServer::begin_shutdown() { impl_->begin_shutdown(); }

}  // namespace ghost::net
