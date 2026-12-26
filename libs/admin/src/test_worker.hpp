#pragma once

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::admin {

// body とパスの変数を持つリクエスト。
inline server::ExchangePtr make_exchange(
    std::string body, router::PathParameters parameters = {}) {
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.body = std::move(body);
  exchange->parameters = std::move(parameters);
  return exchange;
}

// 処理の 1 歩目が管理用のワーカーを使うことを確かめる。
// そのあと work を connection で動かして、続きの処理を返す。
inline server::Next run_work(const server::Step& first,
                             db::Connection& connection) {
  const auto* offload = std::get_if<server::Offload>(&first.action);
  if (offload == nullptr) {
    ADD_FAILURE() << "ワーカーを使わない";
    return [] { return http::Response{.status = 599}; };
  }
  EXPECT_EQ(offload->group, server::WorkerGroup::kAdmin);
  return offload->work(connection);
}

// 続きの処理まで動かした応答を返す。
inline http::Response run_to_end(const server::Step& first,
                                 db::Connection& connection) {
  return std::get<http::Response>(run_work(first, connection)().action);
}

// 流れた SQL を覚え、execute に渡した関数の結果を返す接続。
class FakeConnection final : public db::Connection {
 public:
  using Execute = std::function<db::Result(const std::string& sql)>;

  explicit FakeConnection(Execute execute) : execute_(std::move(execute)) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

  // 流れた順の SQL。確定は COMMIT とする
  std::vector<std::string> statements;

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      connection_.statements.push_back(sql);
      return connection_.execute_(sql);
    }
    void commit() override { connection_.statements.emplace_back("COMMIT"); }

   private:
    FakeConnection& connection_;
  };

  Execute execute_;
};

}  // namespace ghost::admin
