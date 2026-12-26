#include "support/concurrent_requests.hpp"

#include <cstddef>
#include <exception>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "support/http_client.hpp"

namespace ghost::scenario {
namespace {

std::vector<PortRequest> to_load_port(std::vector<HttpRequest> requests) {
  std::vector<PortRequest> result;
  result.reserve(requests.size());
  for (HttpRequest& request : requests) {
    result.push_back({.port = Port::kLoad, .request = std::move(request)});
  }
  return result;
}

HttpResponse send(const PortRequest& request) {
  HttpClient client =
      request.port == Port::kAdmin ? admin_client() : load_client();
  return client.send(request.request);
}

// kept の接続で送る。空なら開いて、残す。
void send_kept(const HttpRequest& request, std::optional<HttpClient>& kept,
               SendResult& result) {
  const bool reused = kept.has_value();
  HttpClient& client = kept ? *kept : kept.emplace(load_client());
  try {
    result.response = client.send(request);
  } catch (...) {
    // 失敗した接続は、次の回に残さない
    kept.reset();
    throw;
  }
  if (reused && result.response.new_connections != 0) {
    result.failure =
        "使い回した接続が切れて、つなぎ直した: " + outcome_of(result.response);
  }
}

}  // namespace

std::string outcome_of(const HttpResponse& response) {
  std::string status = std::to_string(response.status);
  if (response.status < 400) {
    return status;
  }
  try {
    return status + " " +
           response.json().at("error").at("code").get<std::string>();
  } catch (const nlohmann::json::exception&) {
    // 1 件の本文が決めた形でなくても、残りの件数を見られるようにする
    return status + " (code なし) " + response.body;
  }
}

std::string outcome_of(const SendResult& result) {
  return result.failure.empty() ? outcome_of(result.response) : result.failure;
}

OutcomeCounts count_outcomes(const std::vector<SendResult>& results) {
  OutcomeCounts counts;
  for (const SendResult& result : results) {
    ++counts[outcome_of(result)];
  }
  return counts;
}

ConcurrentRequests::ConcurrentRequests(std::vector<HttpRequest> requests)
    : ConcurrentRequests(to_load_port(std::move(requests))) {}

ConcurrentRequests::ConcurrentRequests(std::vector<PortRequest> requests)
    : ConcurrentRequests(std::move(requests), nullptr) {}

ConcurrentRequests::ConcurrentRequests(std::vector<HttpRequest> requests,
                                       KeptConnections& connections)
    : ConcurrentRequests(to_load_port(std::move(requests)), &connections) {}

ConcurrentRequests::ConcurrentRequests(std::vector<PortRequest> requests,
                                       KeptConnections* connections)
    : requests_(std::move(requests)),
      results_(requests_.size()),
      ready_(static_cast<std::ptrdiff_t>(requests_.size())) {
  if (requests_.size() > kMaxConcurrentRequests) {
    throw std::invalid_argument("同時に送る件数が上限を超えた: " +
                                std::to_string(requests_.size()));
  }
  // スレッドが要素を参照するので、作る前に大きさを決める
  if (connections != nullptr &&
      connections->clients_.size() < requests_.size()) {
    connections->clients_.resize(requests_.size());
  }
  threads_.reserve(requests_.size());
  try {
    for (std::size_t i = 0; i < requests_.size(); ++i) {
      threads_.emplace_back([this, i, connections] {
        ready_.arrive_and_wait();
        try {
          if (connections == nullptr) {
            results_[i].response = send(requests_[i]);
          }
          if (connections != nullptr) {
            send_kept(requests_[i].request, connections->clients_[i],
                      results_[i]);
          }
        } catch (const std::exception& error) {
          results_[i].failure = error.what();
        }
        ++completed_;
      });
    }
  } catch (...) {
    // 作れなかった分を数え、作り終えたスレッドが待ち続けるのを防ぐ
    ready_.count_down(
        static_cast<std::ptrdiff_t>(requests_.size() - threads_.size()));
    throw;
  }
}

const std::vector<SendResult>& ConcurrentRequests::wait() & {
  // std::jthread は、壊すときに終わりを待つ
  threads_.clear();
  return results_;
}

std::vector<SendResult> send_together(std::vector<HttpRequest> requests) {
  return send_together(to_load_port(std::move(requests)));
}

std::vector<SendResult> send_together(std::vector<PortRequest> requests) {
  ConcurrentRequests sending(std::move(requests));
  return sending.wait();
}

std::vector<SendResult> send_together(std::vector<HttpRequest> requests,
                                      KeptConnections& connections) {
  ConcurrentRequests sending(std::move(requests), connections);
  return sending.wait();
}

}  // namespace ghost::scenario
