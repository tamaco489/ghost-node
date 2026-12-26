#include "ghost/server/respond.hpp"

#include <thread>

#include "ghost/http/id.hpp"

namespace ghost::server {

Step respond_after_delay(const ExchangePtr& exchange, http::Response response,
                         std::int64_t units) {
  return Wait{.delay = exchange->take_delay(units),
              .next = [response = std::move(response)] { return response; }};
}

std::function<void()> wait_in_row_lock(ExchangePtr exchange) {
  return [exchange = std::move(exchange)] {
    // 1 つの行の取り合いを再現するため、トランザクションを開いたまま、
    // ワーカーのスレッドで待つ
    std::this_thread::sleep_for(exchange->take_delay());
  };
}

std::variant<std::int64_t, http::Error> parse_path_id(const Exchange& exchange,
                                                      const std::string& name) {
  const auto id = http::parse_id(exchange.parameters.at(name));
  if (!id) {
    return http::invalid_id(name);
  }
  return *id;
}

}  // namespace ghost::server
