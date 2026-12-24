#include "ghost/sim/clock.hpp"

namespace ghost::sim {

Clock::TimePoint SystemClock::now() const {
  return std::chrono::system_clock::now();
}

}  // namespace ghost::sim
