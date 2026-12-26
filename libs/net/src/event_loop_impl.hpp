#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "epoll_poller.hpp"
#include "ghost/net/event_loop.hpp"
#include "unique_fd.hpp"

namespace ghost::net {

// fd の通知を受け取る側。
class IoHandler {
 public:
  IoHandler() = default;
  virtual ~IoHandler() = default;

  IoHandler(const IoHandler&) = delete;
  IoHandler& operator=(const IoHandler&) = delete;
  IoHandler(IoHandler&&) = delete;
  IoHandler& operator=(IoHandler&&) = delete;

  virtual void on_io(WatchId id, std::uint32_t events) = 0;
};

class EventLoop::Impl {
 public:
  Impl();

  void run();
  void stop();
  void post(Task task);
  TimerId add_timer(Clock::duration delay, Task task);
  void cancel_timer(TimerId id);

  // fd の監視。
  // 通知は番号で引く。
  // 同じ回の途中で unwatch した fd の残りの通知は、だれにも届かない。
  WatchId watch(const UniqueFd& fd, std::uint32_t events, IoHandler& handler);
  void rewatch(const UniqueFd& fd, WatchId id, std::uint32_t events);
  // fd を閉じる前に呼ぶ。
  void unwatch(const UniqueFd& fd, WatchId id);

  // 今の回の処理がすべて終わってから解放する。
  void release_later(std::shared_ptr<void> object);

 private:
  int prepare_wait();
  void run_posted_tasks();
  void run_expired_timers();
  void wake();

  // release_later に渡されたものは、ほかのメンバーより後に壊れてよい
  std::vector<std::shared_ptr<void>> released_;
  EpollPoller poller_;
  UniqueFd wake_fd_;
  UniqueFd timer_fd_;
  std::unordered_map<WatchId, IoHandler*> handlers_;
  std::uint64_t last_watch_ = 0;
  std::map<TimerId, Task> timers_;
  std::uint64_t last_timer_ = 0;
  // timer_fd_ に設定した時刻。設定していなければ max
  Clock::time_point armed_ = Clock::time_point::max();
  bool stopping_ = false;

  std::mutex mutex_;
  std::vector<Task> posted_;  // mutex_ で守る
};

}  // namespace ghost::net
