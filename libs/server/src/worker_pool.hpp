#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/server/server.hpp"

namespace ghost::server {

using Connections = std::vector<std::unique_ptr<db::Connection>>;

// 処理を渡すときに、キューの上限を見るか。
enum class Admission : std::uint8_t {
  // リクエストの最初の処理。空きがなければ断る
  kFirst,
  // 続きの処理。途中で断ると、済んだ分だけが残るので、上限を超えても受け取る
  kContinuation,
};

// 上限のあるキューと、そこから処理を取り出すスレッドの組。
// スレッドは DB の接続を 1 本ずつ持ち、ほかのスレッドには渡さない。
class WorkerPool {
 public:
  // 処理の結果を、待っている側に渡す。空でもよい。すぐに終わらせる。
  using Delivery = std::function<void()>;
  // ワーカーで動かす処理。Delivery は、次の 2 つのあとに、同じスレッドで呼ぶ。
  // - 処理が持っているものを壊す
  // - 動いている数から外す
  // 結果を受け取った側に、処理がまだ動いているように見せないため。
  // どちらも例外を外に出さない。出すとプロセスが落ちる。
  using Job = std::function<Delivery(db::Connection&)>;

  // connections の数だけスレッドを作る。
  WorkerPool(Connections connections, std::size_t max_queue);
  // 待っている処理を捨て、動いている処理が終わるまで待つ。
  ~WorkerPool();

  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;
  WorkerPool(WorkerPool&&) = delete;
  WorkerPool& operator=(WorkerPool&&) = delete;

  // 受け取らなければ false を返す。止めたあとは、どちらの処理も断る。
  // キューに空きがないときに断るのは、最初の処理だけ。
  [[nodiscard]] bool try_submit(Job job, Admission admission);

  // 待っている処理を捨て、スレッドを終わらせる。動いている処理は待たない。
  void request_stop();

  // 動いている処理があるか。結果を渡しているだけのスレッドは数えない。
  [[nodiscard]] bool has_running_job() const;

 private:
  void work(const std::stop_token& stop, db::Connection& connection);

  const std::size_t max_queue_;
  mutable std::mutex mutex_;
  std::condition_variable_any ready_;
  // ここから 3 つは mutex_ で守る
  std::deque<Job> jobs_;
  std::size_t running_ = 0;
  bool stopped_ = false;
  std::vector<std::jthread> threads_;
};

// WorkerGroup ごとの接続。添え字は WorkerGroup の値。
using WorkerConnections = std::array<Connections, kWorkerGroupCount>;

// ワーカーの数だけ接続を開く。途中で失敗したら、開いた分を閉じて例外を伝える。
[[nodiscard]] WorkerConnections open_connections(
    const ServerOptions& options, const Server::Connect& connect);

// WorkerGroup ごとの WorkerPool。
class WorkerGroups {
 public:
  WorkerGroups(const ServerOptions& options, WorkerConnections connections);

  [[nodiscard]] bool try_submit(WorkerGroup group, WorkerPool::Job job,
                                Admission admission);
  void request_stop();
  [[nodiscard]] bool has_running_job() const;

 private:
  // 添え字は WorkerGroup の値
  std::array<WorkerPool, kWorkerGroupCount> pools_;
};

}  // namespace ghost::server
