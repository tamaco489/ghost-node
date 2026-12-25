#include "worker_pool.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghost::server {
namespace {

Connections open_connections(const WorkerGroupOptions& options,
                             const Server::Connect& connect) {
  Connections connections;
  connections.reserve(options.threads);
  while (connections.size() < options.threads) {
    connections.push_back(connect());
  }
  return connections;
}

}  // namespace

WorkerPool::WorkerPool(Connections connections, std::size_t max_queue)
    : max_queue_(max_queue) {
  if (connections.empty() || max_queue == 0) {
    throw std::invalid_argument(
        "ワーカーのスレッドとキューの上限は 0 より大きくする");
  }
  threads_.reserve(connections.size());
  for (auto& connection : connections) {
    threads_.emplace_back(
        [this, connection = std::move(connection)](
            const std::stop_token& stop) { work(stop, *connection); });
  }
}

WorkerPool::~WorkerPool() { request_stop(); }

bool WorkerPool::try_submit(Job job, Admission admission) {
  {
    const std::scoped_lock lock(mutex_);
    if (stopped_) {
      return false;
    }
    if (admission == Admission::kFirst && jobs_.size() >= max_queue_) {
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

void WorkerPool::work(const std::stop_token& stop, db::Connection& connection) {
  std::unique_lock lock(mutex_);
  while (ready_.wait(lock, stop, [this] { return !jobs_.empty(); })) {
    Job job = std::move(jobs_.front());
    jobs_.pop_front();
    ++running_;
    lock.unlock();
    Delivery deliver = job(connection);
    // 処理が持っているものを壊し終えるまでを、動いている間に数える
    job = nullptr;
    lock.lock();
    --running_;
    lock.unlock();
    if (deliver) {
      deliver();
      deliver = nullptr;
    }
    lock.lock();
  }
}

WorkerConnections open_connections(const ServerOptions& options,
                                   const Server::Connect& connect) {
  return {open_connections(options.general_workers, connect),
          open_connections(options.contention_workers, connect),
          open_connections(options.admin_workers, connect)};
}

WorkerGroups::WorkerGroups(const ServerOptions& options,
                           WorkerConnections connections)
    : pools_{WorkerPool(std::move(connections[0]),
                        options.general_workers.max_queue),
             WorkerPool(std::move(connections[1]),
                        options.contention_workers.max_queue),
             WorkerPool(std::move(connections[2]),
                        options.admin_workers.max_queue)} {}

bool WorkerGroups::try_submit(WorkerGroup group, WorkerPool::Job job,
                              Admission admission) {
  return pools_.at(static_cast<std::size_t>(group))
      .try_submit(std::move(job), admission);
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
