#include "ghost/net/event_loop.hpp"

#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <system_error>
#include <utility>

#include "event_loop_impl.hpp"

namespace ghost::net {
namespace {

// ループ自身の fd の番号。watch で配る番号は、このあとから始まる
constexpr WatchId kWakeWatch{1};
constexpr WatchId kTimerWatch{2};

UniqueFd check_fd(int fd, const char* what) {
  if (fd < 0) {
    throw std::system_error(errno, std::system_category(), what);
  }
  return UniqueFd(fd);
}

// eventfd か timerfd のカウンターを読んで、0 に戻す。
void drain_counter(const UniqueFd& fd) {
  std::uint64_t value = 0;
  if (::read(fd.get(), &value, sizeof(value)) < 0 && errno != EAGAIN &&
      errno != EINTR) {
    throw std::system_error(errno, std::system_category(), "read");
  }
}

}  // namespace

EventLoop::Impl::Impl()
    : wake_fd_(check_fd(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC), "eventfd")),
      // std::chrono::steady_clock は、Linux では CLOCK_MONOTONIC を読む
      timer_fd_(check_fd(
        ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC),
        "timerfd_create"
      )),
      last_watch_(static_cast<std::uint64_t>(kTimerWatch)) {
  poller_.add(wake_fd_, kWakeWatch, EPOLLIN);
  poller_.add(timer_fd_, kTimerWatch, EPOLLIN);
}

void EventLoop::Impl::run() {
  while (!stopping_) {
    bool woken = false;
    for (const epoll_event& event : poller_.wait(prepare_wait())) {
      const WatchId id{event.data.u64};
      if (id == kWakeWatch) {
        drain_counter(wake_fd_);
        woken = true;
        continue;
      }
      if (id == kTimerWatch) {
        drain_counter(timer_fd_);
        armed_ = Clock::time_point::max();
        continue;
      }
      const std::unordered_map<WatchId, IoHandler*>::iterator found =
        handlers_.find(id);
      if (found != handlers_.end()) {
        found->second->on_io(id, event.events);
      }
    }
    // fd の通知を先に処理し、相手が切ったことに早く気づくようにする。
    // 渡された処理やタイマーは、応答を書くことがある。
    // 切れたあとに書いて、書き終えたものとして扱うことを減らすため
    if (woken) {
      run_posted_tasks();
    }
    run_expired_timers();
    released_.clear();
  }
  stopping_ = false;
}

void EventLoop::Impl::stop() {
  post([this] { stopping_ = true; });
}

void EventLoop::Impl::post(Task task) {
  bool was_empty = false;
  {
    const std::scoped_lock lock(mutex_);
    was_empty = posted_.empty();
    posted_.push_back(std::move(task));
  }
  // 空でなければ、先に入れたスレッドが起こしている
  if (was_empty) {
    wake();
  }
}

TimerId EventLoop::Impl::add_timer(Clock::duration delay, Task task) {
  const Clock::time_point now = Clock::now();
  const Clock::duration wait =
    std::clamp(delay, Clock::duration::zero(), Clock::time_point::max() - now);
  const TimerId id{.deadline = now + wait, .sequence = ++last_timer_};
  timers_.emplace(id, std::move(task));
  return id;
}

void EventLoop::Impl::cancel_timer(TimerId id) { timers_.erase(id); }

WatchId EventLoop::Impl::watch(
  const UniqueFd& fd,
  std::uint32_t events,
  IoHandler& handler
) {
  const WatchId id{++last_watch_};
  poller_.add(fd, id, events);
  handlers_.emplace(id, &handler);
  return id;
}

void EventLoop::Impl::rewatch(
  const UniqueFd& fd,
  WatchId id,
  std::uint32_t events
) {
  poller_.modify(fd, id, events);
}

void EventLoop::Impl::unwatch(const UniqueFd& fd, WatchId id) {
  handlers_.erase(id);
  poller_.remove(fd);
}

void EventLoop::Impl::release_later(std::shared_ptr<void> object) {
  released_.push_back(std::move(object));
}

// 次のタイマーに合わせて timerfd を設定し、epoll_wait に渡す待ち時間を返す。
int EventLoop::Impl::prepare_wait() {
  if (timers_.empty()) {
    return -1;
  }
  const Clock::time_point deadline = timers_.begin()->first.deadline;
  // 過ぎた時刻は timerfd に渡さず、待たずに処理する
  if (deadline <= Clock::now()) {
    return 0;
  }
  // 早まるときだけ設定し直す。取り消しで遅くなった分は、起きてから直す
  if (deadline < armed_) {
    const Clock::duration since_epoch = deadline.time_since_epoch();
    const auto seconds =
      std::chrono::duration_cast<std::chrono::seconds>(since_epoch);
    const auto nanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(
        since_epoch - seconds
      );
    itimerspec spec{};
    spec.it_value.tv_sec = seconds.count();
    spec.it_value.tv_nsec = nanoseconds.count();
    // DOC: https://man7.org/linux/man-pages/man2/timerfd_create.2.html
    if (::timerfd_settime(timer_fd_.get(), TFD_TIMER_ABSTIME, &spec, nullptr) !=
        0) {
      throw std::system_error(errno, std::system_category(), "timerfd_settime");
    }
    armed_ = deadline;
  }
  return -1;
}

void EventLoop::Impl::run_posted_tasks() {
  std::vector<Task> tasks;
  {
    const std::scoped_lock lock(mutex_);
    tasks.swap(posted_);
  }
  for (const Task& task : tasks) {
    task();
  }
}

void EventLoop::Impl::run_expired_timers() {
  // 処理の中で足されたタイマーは、次の回に回す。通知の処理を止めないため
  const Clock::time_point now = Clock::now();
  while (!timers_.empty() && timers_.begin()->first.deadline <= now) {
    // 処理の中で取り消されても壊れないように、先に取り出す
    const std::map<TimerId, Task>::node_type timer =
      timers_.extract(timers_.begin());
    timer.mapped()();
  }
}

void EventLoop::Impl::wake() {
  const std::uint64_t value = 1;
  while (::write(wake_fd_.get(), &value, sizeof(value)) < 0) {
    if (errno == EINTR) {
      continue;
    }
    // EAGAIN は、カウンターがあふれるほど起こしてあるという意味
    // DOC: https://man7.org/linux/man-pages/man2/eventfd.2.html
    if (errno == EAGAIN) {
      return;
    }
    throw std::system_error(errno, std::system_category(), "write");
  }
}

EventLoop::EventLoop() : impl_(std::make_unique<Impl>()) {}
EventLoop::~EventLoop() = default;

void EventLoop::run() { impl_->run(); }
void EventLoop::stop() { impl_->stop(); }
void EventLoop::post(Task task) { impl_->post(std::move(task)); }
TimerId EventLoop::add_timer(Clock::duration delay, Task task) {
  return impl_->add_timer(delay, std::move(task));
}
void EventLoop::cancel_timer(TimerId id) { impl_->cancel_timer(id); }

}  // namespace ghost::net
