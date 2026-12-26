#pragma once

#include "ghost/sim/clock.hpp"

namespace ghost::test_support {

// いつも now を返す時計。
class FixedClock final : public sim::Clock {
 public:
  explicit FixedClock(TimePoint now) : now_(now) {}

  [[nodiscard]] TimePoint now() const override { return now_; }

 private:
  TimePoint now_;
};

}  // namespace ghost::test_support
