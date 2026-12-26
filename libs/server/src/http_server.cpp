#include "http_server.hpp"

#include <atomic>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/server/endpoint_injection.hpp"

namespace ghost::server {
namespace {

using Clock = std::chrono::steady_clock;

// 応答を書き終える前に接続が閉じたリクエストを数えるときのステータス
constexpr int kClosedBeforeSent = 499;
// ルートに合わなかったリクエストを数えるときの endpoint
constexpr std::string_view kUnmatched = "unmatched";
// 注入した切断を数えるときの target
constexpr std::string_view kConnectionTarget = "connection";

// 相手が自由に決められるパスは出さず、ルートの形だけを出す。
void log_failure(const Exchange& exchange, std::string_view reason) {
  std::cerr << "リクエストの処理に失敗: " + exchange.request.method + " " +
                   exchange.pattern + ": " + std::string(reason) + "\n";
}

void log_connection_failure(std::string_view reason) {
  std::cerr << "接続の処理に失敗したので閉じる: " + std::string(reason) + "\n";
}

// start が run に渡すもの。
struct Prepared {
  ExchangePtr exchange;
  // 最初に動かす処理
  Next first;
  // 解析できなかったリクエストか
  bool unparsed;
};

// 登録した処理を動かす準備。injection が nullptr なら、何も注入しない。
Prepared prepare_match(http::Request request, router::RouteMatch<Handler> match,
                       sim::Injection* injection) {
  auto exchange = std::make_shared<Exchange>();
  exchange->request = std::move(request);
  exchange->pattern = std::move(match.pattern);
  exchange->parameters = std::move(match.parameters);
  if (injection != nullptr) {
    exchange->injection = std::make_shared<EndpointInjection>(
        *injection, endpoint_name(exchange->request.method, exchange->pattern));
  }
  return {.exchange = exchange,
          .first = [handler = match.handler,
                    exchange] { return (*handler)(exchange); },
          .unparsed = false};
}

// ルートに合わなかったので、処理を動かさずにエラーを返す準備。
Prepared prepare_error(http::Request request, router::RouteError error) {
  auto exchange = std::make_shared<Exchange>();
  exchange->request = std::move(request);
  exchange->pattern = std::move(error.pattern);
  return {.exchange = std::move(exchange),
          .first = [response =
                        http::error_response(error.error)] { return response; },
          // ルートの検索が 400 を返すのは、パスの % が壊れているときだけ
          .unparsed = error.error.status == 400};
}

// ルートを選び、最初に動かす処理を決める。
Prepared prepare(const Server::Router& router, http::Request request,
                 sim::Injection* injection) {
  auto matched = router.match(request);
  if (auto* match = std::get_if<router::RouteMatch<Handler>>(&matched)) {
    return prepare_match(std::move(request), std::move(*match), injection);
  }
  return prepare_error(std::move(request),
                       std::move(std::get<router::RouteError>(matched)));
}

}  // namespace

std::string endpoint_name(std::string_view method, std::string_view pattern) {
  return std::string(method).append(" ").append(pattern);
}

HttpServer::HttpServer(net::EventLoop& loop, WorkerGroups& workers,
                       const net::TcpServerOptions& options,
                       Server::Router router, std::function<void()> on_drained,
                       metrics::Metrics* metrics, sim::Injection* injection)
    : loop_(loop),
      workers_(workers),
      router_(std::move(router)),
      on_drained_(std::move(on_drained)),
      metrics_(metrics),
      injection_(injection),
      tcp_(loop, options, *this) {}

metrics::ConnectionCounts HttpServer::connections() const {
  const net::TcpServerStats stats = tcp_.stats();
  return {.open = stats.open,
          .accepted = stats.accepted,
          .rejected = stats.rejected};
}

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

void HttpServer::on_sent(net::ConnectionId id, TimePoint sent_at) {
  const auto found = connections_.find(id);
  if (found == connections_.end()) {
    return;
  }
  const auto sent = std::exchange(found->second.sending, std::nullopt);
  if (!sent) {
    // 100 Continue を書き終えた
    return;
  }
  count(sent->in_flight, sent->status, sent_at);
  // 届いている次のリクエストは、ここから戻ったあとに渡される
  tcp_.set_processing(id, false);
}

void HttpServer::on_close(net::ConnectionId id, net::CloseReason /*reason*/) {
  forget(id);
  notify_if_drained();
}

net::ReceiveResult HttpServer::receive(net::ConnectionId id,
                                       std::string_view data) {
  Connection& connection = connections_[id];
  const TimePoint received_at = connection.received_at.value_or(Clock::now());
  connection.received_at.reset();
  auto [consumed, result] = connection.parser.parse(data);
  if (auto* request = std::get_if<http::Request>(&result)) {
    // 処理がここで終わっても、残りは戻ったあとに TcpServer が渡し直す。
    // この中で続きを読まないので、続けて届いた件数だけ再帰することはない
    start(id, std::move(*request), received_at);
    return {.used = consumed, .partial = false};
  }
  if (const auto* error = std::get_if<http::ParseError>(&result)) {
    send_response({id, std::make_shared<const Exchange>(), received_at},
                  http::error_response(http::to_error(*error)));
    return {.used = consumed, .partial = false};
  }
  // ここから下は、リクエストがまだ終わりまで届いていないとき
  if (std::holds_alternative<http::ExpectContinue>(result)) {
    if (tcp_.write(id, http::kContinueResponse) ==
        net::WriteResult::kTooLarge) {
      throw std::length_error("送信バッファーの上限が小さすぎる");
    }
  }
  const bool partial = connection.parser.in_progress();
  if (partial) {
    connection.received_at = received_at;
  }
  return {.used = consumed, .partial = partial};
}

void HttpServer::start(net::ConnectionId id, http::Request request,
                       TimePoint received_at) {
  auto [exchange, first, unparsed] =
      prepare(router_, std::move(request), injection_);
  tcp_.set_processing(id, true);
  // このあとは、必ず complete で減らす
  ++in_flight_;
  run({.connection = id,
       .exchange = std::move(exchange),
       .received_at = received_at,
       .unparsed = unparsed},
      std::move(first));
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
  complete(in_flight, response ? std::move(*response)
                               : http::error_response(http::internal_error()));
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
    if (auto* waiting = std::get_if<Suspend>(&step.action)) {
      suspend(in_flight, std::move(*waiting));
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
  const Admission admission =
      in_flight.admitted ? Admission::kContinuation : Admission::kFirst;
  InFlight admitted = in_flight;
  admitted.admitted = true;
  auto job = [this, in_flight = std::move(admitted),
              work = std::move(offload.work)](
                 db::Connection& connection) mutable -> WorkerPool::Delivery {
    Next next;
    try {
      next = work(connection);
    } catch (...) {
      // ループのスレッドで投げ直し、ほかの失敗と同じ所で扱う
      next = [error = std::current_exception()]() -> Step {
        std::rethrow_exception(error);
      };
    }
    return [this, in_flight = std::move(in_flight),
            next = std::move(next)]() mutable {
      loop_.post([this, in_flight = std::move(in_flight),
                  next = std::move(next)]() mutable {
        run(in_flight, std::move(next));
      });
    };
  };
  if (!workers_.try_submit(offload.group, std::move(job), admission)) {
    throw std::runtime_error("ワーカーのキューに空きがないか、停止している");
  }
}

void HttpServer::suspend(const InFlight& in_flight, Suspend suspend) {
  struct Waiting {
    InFlight in_flight;
    Next next;
    std::atomic<bool> woken = false;
  };
  const auto waiting = std::make_shared<Waiting>();
  waiting->in_flight = in_flight;
  waiting->next = std::move(suspend.next);
  try {
    suspend.start([this, alive = std::weak_ptr(alive_), waiting] {
      // ワーカーがすべて終わってから壊すので、調べたあとに壊れることはない
      if (alive.expired() || waiting->woken.exchange(true)) {
        return;
      }
      loop_.post([this, waiting] {
        run(waiting->in_flight, std::move(waiting->next));
      });
    });
  } catch (...) {
    // まだ起こしていなければ、続きを呼ばないようにして 500 にする。
    // 起こしたあとなら、応答は続きに任せる
    if (!waiting->woken.exchange(true)) {
      throw;
    }
    log_failure(*in_flight.exchange, "起こしたあとの Suspend の start の例外");
  }
}

void HttpServer::complete(const InFlight& in_flight, http::Response response) {
  --in_flight_;
  // 応答を書く前に数える。
  // あとに数えると、相手が読む /metrics に、まだ入っていないことがある。
  // 切断にも当たったら、両方を数える
  if (const auto& injection = in_flight.exchange->injection) {
    for (const FailedCall& failed : injection->failed_calls()) {
      count_fault(in_flight, failed.target,
                  failed.result == sim::CallResult::kTimeout
                      ? metrics::FaultKind::kTimeout
                      : metrics::FaultKind::kError);
    }
  }
  respond_unless_reset(in_flight, std::move(response));
  notify_if_drained();
}

void HttpServer::respond_unless_reset(const InFlight& in_flight,
                                      http::Response response) {
  if (is_reset(in_flight)) {
    reset(in_flight);
    return;
  }
  send_response(in_flight, std::move(response));
}

void HttpServer::count_fault(const InFlight& in_flight, std::string_view target,
                             metrics::FaultKind kind) {
  if (metrics_ == nullptr) {
    return;
  }
  try {
    metrics_->count_fault(target, kind);
  } catch (const std::exception& error) {
    // メモリーの不足。数えられなくても、接続の処理は続ける
    log_failure(*in_flight.exchange, error.what());
  }
}

bool HttpServer::is_reset(const InFlight& in_flight) {
  const Exchange& exchange = *in_flight.exchange;
  try {
    return exchange.injection && exchange.injection->is_reset();
  } catch (const std::exception& error) {
    // メモリーの不足。ここから例外を出すとループが止まるので、応答を返す
    log_failure(exchange, error.what());
    return false;
  }
}

void HttpServer::reset(const InFlight& in_flight) {
  // 相手が先に切っていても数える。
  // 件数を「送った件数 × 率」で計算できるようにするため
  count_fault(in_flight, kConnectionTarget, metrics::FaultKind::kReset);
  count(in_flight, kClosedBeforeSent, Clock::now());
  // 続けて届いていたリクエストも、一緒に捨てる
  close(in_flight.connection);
}

void HttpServer::send_response(const InFlight& in_flight,
                               http::Response response) {
  const bool keep_alive = response.keep_alive;
  try {
    if (try_send(in_flight, std::move(response))) {
      return;
    }
    // 差し替えても、接続を閉じる指示は引き継ぐ
    http::Response error = http::error_response(http::internal_error());
    error.keep_alive = keep_alive;
    if (try_send(in_flight, std::move(error))) {
      return;
    }
    log_connection_failure("送信バッファーの上限が小さすぎる");
  } catch (const std::exception& error) {
    log_connection_failure(error.what());
  }
  count(in_flight, kClosedBeforeSent, Clock::now());
  close(in_flight.connection);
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
  if (result == net::WriteResult::kNotOpen) {
    count(in_flight, kClosedBeforeSent, Clock::now());
    return true;
  }
  // ここで覚えれば間に合う。
  // write と finish の中からは、on_sent も on_close も呼ばれないため
  connections_.at(in_flight.connection).sending = {in_flight, response.status};
  return true;
}

void HttpServer::count(const InFlight& in_flight, int status, TimePoint end) {
  if (metrics_ == nullptr) {
    return;
  }
  const Exchange& exchange = *in_flight.exchange;
  // 空のメソッドは other になる
  const std::string_view method =
      in_flight.unparsed ? std::string_view{}
                         : std::string_view{exchange.request.method};
  try {
    metrics_->count_request(
        method, exchange.pattern.empty() ? kUnmatched : exchange.pattern,
        status, end - in_flight.received_at);
  } catch (const std::exception& error) {
    // メモリーの不足。数えられなくても、応答と接続の処理は続ける
    log_failure(exchange, error.what());
  }
}

void HttpServer::close(net::ConnectionId id) {
  // on_close は呼ばれない
  tcp_.close(id);
  forget(id);
  notify_if_drained();
}

void HttpServer::forget(net::ConnectionId id) {
  // 先に表から外し、同じ応答を 2 回数えないようにする
  const auto node = connections_.extract(id);
  if (node && node.mapped().sending) {
    count(node.mapped().sending->in_flight, kClosedBeforeSent, Clock::now());
  }
}

void HttpServer::notify_if_drained() {
  if (is_drained()) {
    on_drained_();
  }
}

}  // namespace ghost::server
