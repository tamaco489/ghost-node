#pragma once

#include <atomic>
#include <memory>
#include <stdexcept>

#include "ghost/db/connection.hpp"

namespace ghost::server {

// DB を使わないテストで、ワーカーに持たせる接続。begin は失敗する。
class FakeConnection final : public db::Connection {
 public:
  // count を渡すと、壊れていない接続の数をそこに数える。
  explicit FakeConnection(std::atomic<int>* count = nullptr) : count_(count) {
    if (count_ != nullptr) {
      ++*count_;
    }
  }
  ~FakeConnection() override {
    if (count_ != nullptr) {
      --*count_;
    }
  }

  FakeConnection(const FakeConnection&) = delete;
  FakeConnection& operator=(const FakeConnection&) = delete;
  FakeConnection(FakeConnection&&) = delete;
  FakeConnection& operator=(FakeConnection&&) = delete;

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    throw std::logic_error("テスト用の接続では、SQL を流せない");
  }

 private:
  std::atomic<int>* count_;
};

inline std::unique_ptr<db::Connection> fake_connect() {
  return std::make_unique<FakeConnection>();
}

}  // namespace ghost::server
