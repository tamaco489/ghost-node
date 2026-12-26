#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>

#include "ghost/sim/clock.hpp"

namespace ghost::sim {

// 動かしている間に、止めたり進めたりできる時刻。初めは実時間を返す。
// どの関数も、複数のスレッドから同時に呼べる。
class AdjustableClock final : public Clock {
 public:
  // 最後にどの関数で変えたか。kOffset は、0 秒進めたときも含む
  enum class Mode : std::uint8_t { kReal, kFixed, kOffset };

  struct Reading {
    Mode mode;
    TimePoint now;
  };

  // base はもとになる実時間。参照を持ち続けるので、この Clock より長く生かす。
  // ロックを持ったまま base.now() を呼ぶ。
  // base はすぐに返り、この Clock を呼ばないものにする。
  explicit AdjustableClock(const Clock& base);
  // 一時オブジェクトは、参照が残ったまま壊れるので受け取らない
  explicit AdjustableClock(const Clock&& base) = delete;

  [[nodiscard]] TimePoint now() const override;

  // 今の動き方と時刻を、同じ時点の組で返す。
  [[nodiscard]] Reading read() const;

  // 実時間に戻す。
  void use_real();

  // time で止める。
  void set_fixed(TimePoint time);

  // 今のこの Clock の時刻に seconds を足し、そこから実時間と同じ速さで進める。
  // 止まっていたときは、止まっていた時刻から動き始める。
  // あふれは確かめない。
  // seconds は 0〜315360000 (10 年) とし、範囲は呼ぶ側で確かめる。
  // TimePoint の端に近い時刻で止めているときは使えない。
  void advance(std::chrono::seconds seconds);

 private:
  const Clock& base_;
  mutable std::mutex mutex_;
  Mode mode_ = Mode::kReal;
  // 値があれば、その時刻で止まっている
  std::optional<TimePoint> fixed_;
  // 止まっていないときに、実時間に足す長さ。0 なら実時間のまま
  TimePoint::duration offset_{0};
};

}  // namespace ghost::sim
