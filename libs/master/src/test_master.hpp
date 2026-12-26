#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "ghost/http/header.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/master/version.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/rfc3339.hpp"

// マスターの単体テストで使う、DB の代わりの接続と、処理の呼び出し。
namespace ghost::master {

// 呼んだ順に、決めた行を返すか、決めた例外を投げる接続。
class FakeConnection final : public db::Connection {
 public:
  explicit FakeConnection(std::vector<std::vector<db::Row>> results)
      : results_(std::move(results)) {}
  explicit FakeConnection(db::Error error) : error_(std::move(error)) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      if (connection_.error_) {
        throw db::Error(*connection_.error_);
      }
      return {.rows = connection_.results_.at(connection_.next_++)};
    }
    void commit() override {}

   private:
    FakeConnection& connection_;
  };

  std::vector<std::vector<db::Row>> results_;
  std::size_t next_ = 0;
  std::optional<db::Error> error_;
};

inline sim::Clock::TimePoint at(const std::string& text) {
  const auto time = sim::parse_rfc3339(text);
  if (!time) {
    throw std::invalid_argument(text);
  }
  return *time;
}

template <typename Loaded>
std::string load_failure(FakeConnection connection) {
  try {
    const Loaded loaded(connection);
  } catch (const std::exception& error) {
    return error.what();
  }
  return "";
}

inline Version make_version() {
  FakeConnection connection(std::vector<std::vector<db::Row>>{
      {{std::string("0123456789ab"),
        db::Timestamp(std::chrono::sys_days(std::chrono::year{2026} /
                                            std::chrono::December / 24) +
                      std::chrono::hours{4} +
                      std::chrono::microseconds{1500})}}});
  return Version(connection);
}

inline http::Response run(const server::Handler& handler,
                          const std::vector<http::Header>& headers = {}) {
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = headers;
  const server::Step step = handler(exchange);
  const auto* wait = std::get_if<server::Wait>(&step.action);
  EXPECT_NE(wait, nullptr);
  if (wait == nullptr) {
    return {};
  }
  EXPECT_EQ(wait->delay, std::chrono::milliseconds{0});
  const server::Step last = wait->next();
  const auto* response = std::get_if<http::Response>(&last.action);
  EXPECT_NE(response, nullptr);
  return response == nullptr ? http::Response{} : *response;
}

inline std::optional<std::string> header_of(const http::Response& response,
                                            const std::string& name) {
  for (const http::Header& header : response.headers) {
    if (header.name == name) {
      return header.value;
    }
  }
  return std::nullopt;
}

}  // namespace ghost::master
