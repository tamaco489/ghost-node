#include "worker_pool.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghost::server {

WorkerPool::WorkerPool(const WorkerGroupOptions& options)
    : max_queue_(options.max_queue) {
  if (options.threads == 0 || options.max_queue == 0) {
    throw std::invalid_argument(
        "ワーカーのスレッドとキューの上限は 0 より大きくする");
  }
  threads_.reserve(options.threads);
  for (std::size_t i = 0; i < options.threads; ++i) {
    threads_.emplace_back([this](const std::stop_token& stop) { work(stop); });
  }
}

WorkerPool::~WorkerPool() { request_stop(); }

bool WorkerPool::try_submit(Job job) {
  {
    const std::scoped_lock lock(mutex_);
    if (stopped_ || jobs_.size() >= max_queue_) {
      return false;
    }
    jobs_.push_back(std::move(job));
  }
  ready_.notify_one();
  return true;
}

void WorkerPool::request_stop() {
  // 処理が持っているものを、ロックの外で壊す
  std::deque<Job> discarded;
  {
    const std::scoped_lock lock(mutex_);
    stopped_ = true;
    discarded.swap(jobs_);
  }
  for (std::jthread& thread : threads_) {
    thread.request_stop();
  }
}

bool WorkerPool::has_running_job() const {
  const std::scoped_lock lock(mutex_);
  return running_ > 0;
}

void WorkerPool::work(const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  while (ready_.wait(lock, stop, [this] { return !jobs_.empty(); })) {
    Job job = std::move(jobs_.front());
    jobs_.pop_front();
    ++running_;
    lock.unlock();
    job();
    // 処理が持っているものを壊し終えるまでを、動いている間に数える
    job = nullptr;
    lock.lock();
    --running_;
  }
}

WorkerGroups::WorkerGroups(const ServerOptions& options)
    : pools_{WorkerPool(options.general_workers),
             WorkerPool(options.contention_workers),
             WorkerPool(options.admin_workers)} {}

bool WorkerGroups::try_submit(WorkerGroup group, WorkerPool::Job job) {
  return pools_.at(static_cast<std::size_t>(group)).try_submit(std::move(job));
}

void WorkerGroups::request_stop() {
  for (WorkerPool& pool : pools_) {
    pool.request_stop();
  }
}

bool WorkerGroups::has_running_job() const {
  return std::ranges::any_of(
      pools_, [](const WorkerPool& pool) { return pool.has_running_job(); });
}

}  // namespace ghost::server
