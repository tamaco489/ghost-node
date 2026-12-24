#include "http_server.hpp"

#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "ghost/http/error.hpp"

namespace ghost::server {
namespace {

http::Response internal_error() {
  return http::error_response({.status = 500,
                               .code = "internal_error",
                               .message = "internal server error"});
}

// 相手が自由に決められるパスは出さず、ルートの形だけを出す。
void log_failure(const Exchange& exchange, std::string_view reason) {
  std::cerr << "リクエストの処理に失敗: " + exchange.request.method + " " +
                   exchange.pattern + ": " + std::string(reason) + "\n";
}

void log_connection_failure(std::string_view reason) {
  std::cerr << "接続の処理に失敗したので閉じる: " + std::string(reason) + "\n";
}

}  // namespace

HttpServer::HttpServer(net::EventLoop& loop, WorkerGroups& workers,
                       const net::TcpServerOptions& options,
                       Server::Router router, std::function<void()> on_drained)
    : loop_(loop),
      workers_(workers),
      router_(std::move(router)),
      on_drained_(std::move(on_drained)),
      tcp_(loop, options, *this) {}

void HttpServer::begin_shutdown() {
  stopping_ = true;
  tcp_.begin_shutdown();
  notify_if_drained();
}

bool HttpServer::is_drained() const {
  return stopping_ && in_flight_ == 0 && tcp_.stats().open == 0;
}

net::ReceiveResult HttpServer::on_receive(net::ConnectionId id,
                                          std::string_view data) {
  // ここから例外を出すとループが止まるので、この接続だけを閉じる
  try {
    return receive(id, data);
  } catch (const std::exception& error) {
    log_connection_failure(error.what());
  }
  close(id);
  return {};
}

void HttpServer::on_close(net::ConnectionId id, net::CloseReason /*reason*/) {
  parsers_.erase(id);
  notify_if_drained();
}

net::ReceiveResult HttpServer::receive(net::ConnectionId id,
                                       std::string_view data) {
  http::RequestParser& parser = parsers_[id];
  auto [consumed, result] = parser.parse(data);
  if (std::holds_alternative<http::ExpectContinue>(result)) {
    if (tcp_.write(id, http::kContinueResponse) ==
        net::WriteResult::kTooLarge) {
      throw std::length_error("送信バッファーの上限が小さすぎる");
    }
  } else if (auto* request = std::get_if<http::Request>(&result)) {
    // 処理がここで終わっても、残りは戻ったあとに TcpServer が渡し直す。
    // この中で続きを読まないので、続けて届いた件数だけ再帰することはない
    start(id, std::move(*request));
    return {.used = consumed, .partial = false};
  } else if (const auto* error = std::get_if<http::ParseError>(&result)) {
    send_response({id, std::make_shared<const Exchange>()},
                  http::error_response(http::to_error(*error)));
    return {.used = consumed, .partial = false};
  }
  return {.used = consumed, .partial = parser.in_progress()};
}

void HttpServer::start(net::ConnectionId id, http::Request request) {
  auto matched = router_.match(request);
  auto exchange = std::make_shared<Exchange>();
  exchange->request = std::move(request);
  Next first;
  if (auto* found = std::get_if<router::RouteMatch<Handler>>(&matched)) {
    exchange->pattern = std::move(found->pattern);
    exchange->parameters = std::move(found->parameters);
    first = [handler = found->handler, exchange] {
      return (*handler)(exchange);
    };
  } else {
    auto& error = std::get<router::RouteError>(matched);
    exchange->pattern = std::move(error.pattern);
    first = [response = http::error_response(error.error)] { return response; };
  }
  tcp_.set_processing(id, true);
  // このあとは、必ず complete で減らす
  ++in_flight_;
  run({id, std::move(exchange)}, std::move(first));
}

void HttpServer::run(const InFlight& in_flight, Next next) {
  std::optional<http::Response> response;
  try {
    response = advance(in_flight, std::move(next));
    if (!response) {
      return;
    }
  } catch (const std::exception& error) {
    log_failure(*in_flight.exchange, error.what());
  } catch (...) {
    log_failure(*in_flight.exchange, "std::exception ではない例外");
  }
  complete(in_flight, response ? std::move(*response) : internal_error());
}

std::optional<http::Response> HttpServer::advance(const InFlight& in_flight,
                                                  Next next) {
  while (true) {
    // next が空なら std::bad_function_call が出て、500 になる
    Step step = next();
    if (auto* response = std::get_if<http::Response>(&step.action)) {
      return std::move(*response);
    }
    if (auto* work = std::get_if<Offload>(&step.action)) {
      offload(in_flight, std::move(*work));
      return std::nullopt;
    }
    auto& wait = std::get<Wait>(step.action);
    if (wait.delay > wait.delay.zero()) {
      loop_.add_timer(wait.delay,
                      [this, in_flight, next = std::move(wait.next)]() mutable {
                        run(in_flight, std::move(next));
                      });
      return std::nullopt;
    }
    next = std::move(wait.next);
  }
}

void HttpServer::offload(const InFlight& in_flight, Offload offload) {
  auto job = [this, in_flight = in_flight,
              work = std::move(offload.work)]() mutable {
    Next next;
    try {
      next = work();
    } catch (...) {
      // ループのスレッドで投げ直し、ほかの失敗と同じ所で扱う
      next = [error = std::current_exception()]() -> Step {
        std::rethrow_exception(error);
      };
    }
    // 処理が持っているものは、続きが動き出す前に、このスレッドで壊す
    work = nullptr;
    loop_.post([this, in_flight = std::move(in_flight),
                next = std::move(next)]() mutable {
      run(in_flight, std::move(next));
    });
  };
  if (!workers_.try_submit(offload.group, std::move(job))) {
    throw std::runtime_error("ワーカーのキューに空きがない");
  }
}

void HttpServer::complete(const InFlight& in_flight, http::Response response) {
  --in_flight_;
  try {
    send_response(in_flight, std::move(response));
  } catch (const std::exception& error) {
    log_connection_failure(error.what());
    close(in_flight.connection);
  }
  notify_if_drained();
}

void HttpServer::send_response(const InFlight& in_flight,
                               http::Response response) {
  const bool keep_alive = response.keep_alive;
  if (!try_send(in_flight, std::move(response))) {
    // 差し替えても、接続を閉じる指示は引き継ぐ
    http::Response error = internal_error();
    error.keep_alive = keep_alive;
    if (!try_send(in_flight, std::move(error))) {
      throw std::length_error("送信バッファーの上限が小さすぎる");
    }
  }
  // 届いている次のリクエストは、今の呼び出しから戻ったあとに渡される
  tcp_.set_processing(in_flight.connection, false);
}

bool HttpServer::try_send(const InFlight& in_flight, http::Response response) {
  const http::Request& request = in_flight.exchange->request;
  response.keep_alive = response.keep_alive && request.keep_alive && !stopping_;
  response.omit_body = response.omit_body || request.method == "HEAD";

  std::string bytes;
  try {
    bytes = writer_.serialize(response, clock_.now());
  } catch (const std::invalid_argument& error) {
    log_failure(*in_flight.exchange, error.what());
    return false;
  }
  const auto result = response.keep_alive
                          ? tcp_.write(in_flight.connection, bytes)
                          : tcp_.finish(in_flight.connection, bytes);
  if (result == net::WriteResult::kTooLarge) {
    log_failure(*in_flight.exchange, "応答が送信バッファーの上限を超える");
    return false;
  }
  return true;
}

void HttpServer::close(net::ConnectionId id) {
  // on_close は呼ばれない
  tcp_.close(id);
  parsers_.erase(id);
  notify_if_drained();
}

void HttpServer::notify_if_drained() {
  if (is_drained()) {
    on_drained_();
  }
}

}  // namespace ghost::server
