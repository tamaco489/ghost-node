#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <functional>
#include <memory>

namespace ghost::net {

// 登録したタイマーを指す値。既定値は、どのタイマーも指さない。
struct TimerId {
  std::chrono::steady_clock::time_point deadline;
  std::uint64_t sequence = 0;

  std::strong_ordering operator<=>(const TimerId&) const = default;
};

// 1 本のスレッドで動く、epoll のイベントループ。
//
// post と stop は、どのスレッドからも呼べる。
// ほかの関数は、ループのスレッドか、run を呼ぶ前にだけ呼ぶ。
// 渡した処理から出た例外は、run の外へそのまま伝わる。
// 例外で抜けたら、再び run を呼べない。
// post や stop を呼ぶスレッドをすべて join してから、壊す。
class EventLoop {
 public:
  using Clock = std::chrono::steady_clock;
  using Task = std::function<void()>;

  EventLoop();
  ~EventLoop();

  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;
  EventLoop(EventLoop&&) = delete;
  EventLoop& operator=(EventLoop&&) = delete;

  // stop が呼ばれるまで、呼んだスレッドで処理を続ける。入れ子では呼べない。
  void run();

  // run を終わらせる。先に post した処理は、終わる前に動く。
  // run の前に呼ぶと、次の run がすぐに終わる。
  void stop();

  // ループのスレッドで動かす処理を渡す。渡した順に動く。
  void post(Task task);

  // delay がたったあとに、1 回だけ動かす。
  // 0 以下なら、今動いている処理から戻ったあとに、待たずに動かす。
  // add_timer の中では動かさない。
  TimerId add_timer(Clock::duration delay, Task task);

  // まだ動いていないタイマーを取り消す。終わったタイマーなら、何もしない。
  void cancel_timer(TimerId id);

 private:
  friend class Listener;
  friend class TcpServer;
  class Impl;

  std::unique_ptr<Impl> impl_;
};

}  // namespace ghost::net
