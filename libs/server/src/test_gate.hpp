#pragma once

#include <atomic>
#include <chrono>
#include <semaphore>

namespace ghost::server {

// テストで使う、開くまでワーカーの処理を止めておく門。
class Gate {
 public:
  // 入ったことを知らせ、開くまで待つ。
  void pass() {
    ++entered_count_;
    entered_.release();
    open_.wait(false);
  }

  // まだ待っていない 1 件が入るのを待つ。入らなければ false を返す。
  [[nodiscard]] bool wait_entered() {
    constexpr std::chrono::seconds kGuard{20};
    return entered_.try_acquire_for(kGuard);
  }

  // これまでに入った数。
  [[nodiscard]] int entered_count() const { return entered_count_; }

  // 待っている処理をすべて通す。このあとに入る処理は待たない。
  void open() {
    open_ = true;
    open_.notify_all();
  }

 private:
  std::counting_semaphore<> entered_{0};
  std::atomic<int> entered_count_ = 0;
  std::atomic<bool> open_ = false;
};

// 壊れるときに門を開く。ワーカーを持つものより後に宣言すると、テストが途中で
// 抜けても、ワーカーの join で止まらない。
class GateOpener {
 public:
  explicit GateOpener(Gate& gate) : gate_(gate) {}
  ~GateOpener() { gate_.open(); }

  GateOpener(const GateOpener&) = delete;
  GateOpener& operator=(const GateOpener&) = delete;
  GateOpener(GateOpener&&) = delete;
  GateOpener& operator=(GateOpener&&) = delete;

 private:
  Gate& gate_;
};

}  // namespace ghost::server
