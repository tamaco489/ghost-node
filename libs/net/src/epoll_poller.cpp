#include "epoll_poller.hpp"

#include <cerrno>
#include <system_error>

namespace ghost::net {
namespace {

epoll_event make_event(WatchId id, std::uint32_t events) {
  epoll_event event{};
  event.events = events;
  event.data.u64 = static_cast<std::uint64_t>(id);
  return event;
}

}  // namespace

EpollPoller::EpollPoller() : epoll_fd_(::epoll_create1(EPOLL_CLOEXEC)) {
  if (!epoll_fd_) {
    throw std::system_error(errno, std::system_category(), "epoll_create1");
  }
}

void EpollPoller::add(const UniqueFd& fd, WatchId id, std::uint32_t events) {
  epoll_event event = make_event(id, events);
  control(EPOLL_CTL_ADD, fd, &event);
}

void EpollPoller::modify(const UniqueFd& fd, WatchId id, std::uint32_t events) {
  epoll_event event = make_event(id, events);
  control(EPOLL_CTL_MOD, fd, &event);
}

void EpollPoller::remove(const UniqueFd& fd) {
  control(EPOLL_CTL_DEL, fd, nullptr);
}

std::span<const epoll_event> EpollPoller::wait(int timeout_ms) {
  const int count = ::epoll_wait(epoll_fd_.get(), events_.data(),
                                 static_cast<int>(events_.size()), timeout_ms);
  if (count < 0) {
    if (errno == EINTR) {
      return {};
    }
    throw std::system_error(errno, std::system_category(), "epoll_wait");
  }
  return std::span(events_).first(static_cast<std::size_t>(count));
}

void EpollPoller::control(int operation, const UniqueFd& fd,
                          epoll_event* event) {
  if (::epoll_ctl(epoll_fd_.get(), operation, fd.get(), event) != 0) {
    throw std::system_error(errno, std::system_category(), "epoll_ctl");
  }
}

}  // namespace ghost::net
