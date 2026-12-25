#include "ghost/server/handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "test_connection.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

// ワーカーで値を作り、少し待ってから応答を返す処理。
Step slow_echo(const ExchangePtr& exchange) {
  if (exchange->request.body.empty()) {
    return http::Response{.status = 400};
  }
  return on_worker(
      WorkerGroup::kContention,
      [exchange](db::Connection&) {
        return std::make_unique<std::string>(exchange->request.body);
      },
      [](std::unique_ptr<std::string> body) {
        return Wait{.delay = milliseconds{30}, .next = [body = *body] {
                      return http::Response{.body = body};
                    }};
      });
}

ExchangePtr make_exchange(std::string body) {
  auto exchange = std::make_shared<Exchange>();
  exchange->request.body = std::move(body);
  return exchange;
}

// サーバー、ワーカー、時間を使わずに、処理を順に進めて確かめられる。
TEST(Handler, StepsCanBeCheckedWithoutServer) {
  Step step = slow_echo(make_exchange("hello"));
  auto* offload = std::get_if<Offload>(&step.action);
  ASSERT_NE(offload, nullptr);
  EXPECT_EQ(offload->group, WorkerGroup::kContention);

  FakeConnection connection;
  Step waiting = offload->work(connection)();
  auto* wait = std::get_if<Wait>(&waiting.action);
  ASSERT_NE(wait, nullptr);
  EXPECT_EQ(wait->delay, milliseconds{30});

  Step last = wait->next();
  auto* response = std::get_if<http::Response>(&last.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->body, "hello");
}

TEST(Handler, CanRespondAtOnce) {
  Step step = slow_echo(make_exchange(""));
  auto* response = std::get_if<http::Response>(&step.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, 400);
}

TEST(Handler, TakesNoDelayWithoutInjection) {
  const auto exchange = make_exchange("");
  EXPECT_EQ(exchange->take_delay(), milliseconds{0});
  EXPECT_EQ(exchange->take_delay(1), milliseconds{0});
}

TEST(Handler, TakesNoDatabaseFaultWithoutInjection) {
  const auto exchange = make_exchange("");
  for (int i = 0; i < 2; ++i) {
    const auto fault = exchange->take_database_fault();
    EXPECT_EQ(fault.result, sim::CallResult::kSuccess);
    EXPECT_EQ(fault.delay, milliseconds{0});
  }
}

TEST(Handler, WorkReceivesConnectionOfWorker) {
  FakeConnection connection;
  const Offload offload = on_worker(
      WorkerGroup::kGeneral,
      [&connection](db::Connection& received) {
        return &received == &connection;
      },
      [](bool same) { return http::Response{.status = same ? 200 : 500}; });
  Step last = offload.work(connection)();
  auto* response = std::get_if<http::Response>(&last.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, 200);
}

TEST(Handler, WorkFailureComesOutOfWork) {
  const Offload offload = on_worker(
      WorkerGroup::kGeneral,
      [](db::Connection&) -> int { throw std::runtime_error("x"); },
      [](int) { return http::Response{}; });
  FakeConnection connection;
  EXPECT_THROW(static_cast<void>(offload.work(connection)), std::runtime_error);
}

}  // namespace
}  // namespace ghost::server
