#include "ghost/test_support/run_concurrently.hpp"

#include <cstddef>
#include <exception>
#include <latch>
#include <memory>
#include <thread>

#include "ghost/test_support/database.hpp"

namespace ghost::test_support {

std::vector<std::string> run_concurrently(
    std::int64_t count,
    const std::function<std::string(db::Connection&, std::int64_t)>& work) {
  std::vector<std::string> results(static_cast<std::size_t>(count));
  std::latch ready(count);
  {
    std::vector<std::jthread> threads;
    threads.reserve(results.size());
    for (std::int64_t i = 0; i < count; ++i) {
      threads.emplace_back([&, i] {
        std::string& result = results.at(static_cast<std::size_t>(i));
        std::unique_ptr<db::Connection> connection;
        try {
          connection = connect();
        } catch (const std::exception& error) {
          result = error.what();
        }
        // 失敗しても数え、ほかのスレッドが待ち続けないようにする。
        // 数えるのはここの 1 回だけにする
        ready.arrive_and_wait();
        if (connection == nullptr) {
          return;
        }
        try {
          result = work(*connection, i);
        } catch (const std::exception& error) {
          result = error.what();
        }
      });
    }
  }
  return results;
}

}  // namespace ghost::test_support
