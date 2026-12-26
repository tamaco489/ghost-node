#include "ghost/server/handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <variant>

#include "test_connection.hpp"

namespace ghost::server {
namespace {

using std::chrono::milliseconds;

// ワーカーで値を作り、少し待ってから応答を返す処理。
Step slow_echo(const ExchangePtr& exchange) {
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

}  // namespace
}  // namespace ghost::server
