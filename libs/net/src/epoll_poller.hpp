#pragma once

#include <sys/epoll.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "unique_fd.hpp"

namespace ghost::net {

// 監視の登録の番号。fd と違い、使い回さない。
enum class WatchId : std::uint64_t {};

// epoll の fd を持つ、薄い包み。レベルトリガーで使う。
class EpollPoller {
 public:
  EpollPoller();

  void add(const UniqueFd& fd, WatchId id, std::uint32_t events);
  void modify(const UniqueFd& fd, WatchId id, std::uint32_t events);
  void remove(const UniqueFd& fd);

  // 通知を待つ。結果は、次に呼ぶまで使える。シグナルで中断したら空を返す。
  // timeout_ms が -1 なら、通知が来るまで待つ。
  std::span<const epoll_event> wait(int timeout_ms);

 private:
  static constexpr std::size_t kMaxEvents = 256;

  void control(int operation, const UniqueFd& fd, epoll_event* event);

  UniqueFd epoll_fd_;
  std::array<epoll_event, kMaxEvents> events_{};
};

}  // namespace ghost::net
