#pragma once

#include <chrono>
#include <functional>
#include <thread>

namespace ghost::scenario {

// done が true を返すまで、interval ごとに確かめて待つ。
// 20 秒までに返さなければ false を返す。
// 20 秒は、待ちが終わらないときに、テストを失敗させるための上限
[[nodiscard]] inline bool wait_until(
  const std::function<bool()>& done,
  std::chrono::milliseconds interval = std::chrono::milliseconds{1}
) {
  const std::chrono::steady_clock::time_point deadline =
    std::chrono::steady_clock::now() + std::chrono::seconds{20};
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(interval);
  }
  return true;
}

}  // namespace ghost::scenario
