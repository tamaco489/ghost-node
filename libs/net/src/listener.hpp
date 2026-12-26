#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "event_loop_impl.hpp"
#include "unique_fd.hpp"

namespace ghost::net {

// 1 つのポートで待ち受け、受け付けた接続の fd を渡す。
// pause_count のほかは、ループのスレッドか、ループが動いていないときに呼ぶ。
class Listener final : public IoHandler {
 public:
  // ループのスレッドで、接続を受け付けるたびに呼ばれる。
  using OnAccept = std::function<void(UniqueFd)>;

  // 待ち受けを始める。例外は listen_on と同じ。
  Listener(
    EventLoop::Impl& loop,
    const std::string& address,
    std::uint16_t port,
    OnAccept on_accept
  );
  ~Listener() override;

  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  Listener(Listener&&) = delete;
  Listener& operator=(Listener&&) = delete;

  [[nodiscard]] std::uint16_t port() const { return port_; }

  // fd などが足りず、受け付けを一時的に止めた累計。どのスレッドからも読める。
  [[nodiscard]] std::uint64_t pause_count() const {
    return paused_.load(std::memory_order_relaxed);
  }

  // 待ち受けをやめる。2 回目からは何もしない。
  void stop();

  void on_io(WatchId id, std::uint32_t events) override;

 private:
  void accept_connections();
  void pause();

  EventLoop::Impl& loop_;
  const OnAccept on_accept_;
  UniqueFd fd_;
  const std::uint16_t port_;
  const WatchId watch_;
  TimerId resume_;
  std::atomic<std::uint64_t> paused_ = 0;
};

}  // namespace ghost::net
