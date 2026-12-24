#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

#include "ghost/server/handler.hpp"
#include "ghost/server/server.hpp"

namespace ghost::server {

// 上限のあるキューと、そこから処理を取り出すスレッドの組。
class WorkerPool {
 public:
  // 例外を外に出さない処理だけを渡す。出すとプロセスが落ちる。
  using Job = std::function<void()>;

  explicit WorkerPool(const WorkerGroupOptions& options);
  // 待っている処理を捨て、動いている処理が終わるまで待つ。
  ~WorkerPool();

  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;
  WorkerPool(WorkerPool&&) = delete;
  WorkerPool& operator=(WorkerPool&&) = delete;

  // キューに空きがないときと、止めたあとは、受け取らずに false を返す。
  [[nodiscard]] bool try_submit(Job job);

  // 待っている処理を捨て、スレッドを終わらせる。動いている処理は待たない。
  void request_stop();

  [[nodiscard]] bool has_running_job() const;

 private:
  void work(const std::stop_token& stop);

  const std::size_t max_queue_;
  mutable std::mutex mutex_;
  std::condition_variable_any ready_;
  // ここから 3 つは mutex_ で守る
  std::deque<Job> jobs_;
  std::size_t running_ = 0;
  bool stopped_ = false;
  std::vector<std::jthread> threads_;
};

// WorkerGroup ごとの WorkerPool。
class WorkerGroups {
 public:
  explicit WorkerGroups(const ServerOptions& options);

  [[nodiscard]] bool try_submit(WorkerGroup group, WorkerPool::Job job);
  void request_stop();
  [[nodiscard]] bool has_running_job() const;

 private:
  // 添え字は WorkerGroup の値
  std::array<WorkerPool, 3> pools_;
};

}  // namespace ghost::server
