#include "listener.hpp"

#include <sys/socket.h>

#include <cerrno>
#include <chrono>
#include <utility>

#include "socket.hpp"

namespace ghost::net {
namespace {

// 1 回に受け付ける数の上限。1 つの相手にかかりきりにならないようにする。
// 残りは、レベルトリガーなので次の回に続ける
constexpr int kMaxAcceptsPerEvent = 64;

// fd などが足りないときに、受け付けを止める時間
constexpr EventLoop::Clock::duration kAcceptPause =
    std::chrono::milliseconds{100};

}  // namespace

Listener::Listener(EventLoop::Impl& loop, const std::string& address,
                   std::uint16_t port, OnAccept on_accept)
    : loop_(loop),
      on_accept_(std::move(on_accept)),
      fd_(listen_on(address, port)),
      port_(local_port(fd_)),
      watch_(loop_.watch(fd_, EPOLLIN, *this)) {}

Listener::~Listener() { stop(); }

void Listener::stop() {
  loop_.cancel_timer(resume_);
  if (fd_) {
    loop_.unwatch(fd_, watch_);
    fd_.reset();
  }
}

void Listener::on_io(WatchId /*id*/, std::uint32_t /*events*/) {
  accept_connections();
}

// DOC: https://man7.org/linux/man-pages/man2/accept4.2.html
void Listener::accept_connections() {
  for (int i = 0; i < kMaxAcceptsPerEvent; ++i) {
    UniqueFd accepted(
        ::accept4(fd_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
    if (accepted) {
      on_accept_(std::move(accepted));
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
        pause();
        return;
    }
  }
}

void Listener::pause() {
  paused_.fetch_add(1, std::memory_order_relaxed);
  loop_.rewatch(fd_, watch_, 0);
  resume_ = loop_.add_timer(kAcceptPause,
                            [this] { loop_.rewatch(fd_, watch_, EPOLLIN); });
}

}  // namespace ghost::net
