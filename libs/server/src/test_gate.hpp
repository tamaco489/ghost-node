#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <semaphore>

namespace ghost::server {

// 待ちが終わらないときに、テストを失敗させるまでの時間
inline constexpr std::chrono::seconds kGuard{20};

// 決めた回数だけ count_down が呼ばれるのを、期限を付けて待つ。
// std::latch の待ちには、期限を付けられない。
// 来ないと、テスト全体の期限まで止まる。
class TimedLatch {
 public:
  explicit TimedLatch(int expected) : remaining_(expected) {}

  void count_down() {
    const std::scoped_lock lock(mutex_);
    --remaining_;
    // 待つ側が戻ってすぐに壊しても触らないように、ロックの中で起こす
    changed_.notify_all();
  }

  // そろうのを待つ。期限までにそろわなければ false を返す。
  [[nodiscard]] bool wait() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kGuard, [this] { return remaining_ <= 0; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  int remaining_;
};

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
  [[nodiscard]] bool wait_entered() { return entered_.try_acquire_for(kGuard); }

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

// 壊れるときに門を開く。
// ワーカーを持つものより後に宣言する。
// そうすると、テストが途中で抜けても、ワーカーの join で止まらない。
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
