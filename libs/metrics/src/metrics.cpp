#include "ghost/metrics/metrics.hpp"

#include <algorithm>
#include <cassert>
#include <format>
#include <iterator>
#include <numeric>

namespace ghost::metrics {
namespace {

using std::chrono_literals::operator""ms;

// 区切りの上限。その値ちょうどを含む。小さい順に並べる
constexpr auto kBounds = std::to_array<std::chrono::nanoseconds>(
  {1ms,   2ms,   5ms,   10ms,   20ms,   30ms,   50ms,   100ms,  150ms,  200ms,
   300ms, 500ms, 800ms, 1000ms, 1500ms, 2000ms, 3000ms, 3500ms, 5000ms, 10000ms}
);
static_assert(std::ranges::is_sorted(kBounds));

constexpr auto kMethods =
  std::to_array<std::string_view>({"GET", "POST", "PUT", "DELETE"});

std::string_view method_label(std::string_view method) {
  return std::ranges::find(kMethods, method) != kMethods.end() ? method
                                                               : "other";
}

std::string_view kind_label(FaultKind kind) {
  switch (kind) {
    case FaultKind::kError:
      return "error";
    case FaultKind::kTimeout:
      return "timeout";
    case FaultKind::kReset:
      return "reset";
  }
}

std::string escape(std::string_view value) {
  std::string escaped;
  for (const char c : value) {
    switch (c) {
      case '\\':
        escaped += R"(\\)";
        break;
      case '"':
        escaped += R"(\")";
        break;
      case '\n':
        escaped += R"(\n)";
        break;
      default:
        escaped += c;
    }
  }
  return escaped;
}

// 秒の 10 進数にする。浮動小数を通さないので、誤差が出ない
std::string seconds_text(std::chrono::nanoseconds duration) {
  const auto seconds =
    std::chrono::duration_cast<std::chrono::seconds>(duration);
  std::string text =
    std::format("{}.{:09}", seconds.count(), (duration - seconds).count());
  // 小数の終わりの 0 と、残った小数点を取る
  text.erase(text.find_last_not_of('0') + 1);
  if (text.ends_with('.')) {
    text.pop_back();
  }
  return text;
}

// リクエストの件数と時間に付けるラベル。
std::string request_labels(
  const std::tuple<std::string, std::string, int>& key
) {
  const auto& [method, endpoint, status] = key;
  return std::format(
    R"(method="{}",endpoint="{}",status="{}")", method, escape(endpoint), status
  );
}

void append_connections(
  std::string& text,
  const ConnectionCounts& connections
) {
  std::format_to(
    std::back_inserter(text),
    "# HELP ghost_node_http_connections Number of open connections.\n"
    "# TYPE ghost_node_http_connections gauge\n"
    "ghost_node_http_connections {}\n"
    "# HELP ghost_node_http_connections_accepted_total Number of accepted "
    "connections.\n"
    "# TYPE ghost_node_http_connections_accepted_total counter\n"
    "ghost_node_http_connections_accepted_total {}\n"
    "# HELP ghost_node_http_connections_rejected_total Number of connections "
    "closed on accept because the limit was exceeded.\n"
    "# TYPE ghost_node_http_connections_rejected_total counter\n"
    "ghost_node_http_connections_rejected_total {}\n",
    connections.open, connections.accepted, connections.rejected
  );
}

}  // namespace

void Metrics::count_request(
  std::string_view method,
  std::string_view endpoint,
  int status,
  std::chrono::steady_clock::duration duration
) {
  assert(duration >= duration.zero());
  const std::tuple key(method_label(method), endpoint, status);
  std::map<std::tuple<std::string, std::string, int>, Requests, std::less<>>::
    iterator found = requests_.find(key);
  if (found == requests_.end()) {
    found = requests_.emplace(key, Requests{}).first;
  }
  auto& [buckets, sum] = found->second;
  static_assert(kBounds.size() + 1 == kBucketCount);
  // どの上限よりも長ければ、最後の +Inf に入る
  const std::chrono::nanoseconds* const bound =
    std::ranges::lower_bound(kBounds, duration);
  ++buckets.at(static_cast<std::size_t>(bound - kBounds.begin()));
  sum += duration;
}

void Metrics::count_fault(std::string_view target, FaultKind kind) {
  const std::tuple key(target, kind);
  std::map<std::tuple<std::string, FaultKind>, std::uint64_t, std::less<>>::
    iterator found = faults_.find(key);
  if (found == faults_.end()) {
    found = faults_.emplace(key, 0U).first;
  }
  ++found->second;
}

// DOC: https://prometheus.io/docs/instrumenting/exposition_formats/
std::string Metrics::to_text(const ConnectionCounts& connections) const {
  std::string text;
  append_request_counts(text);
  append_request_durations(text);
  append_connections(text, connections);
  append_faults(text);
  return text;
}

void Metrics::append_request_counts(std::string& text) const {
  const std::back_insert_iterator<std::string> out = std::back_inserter(text);
  text +=
    "# HELP ghost_node_http_requests_total Number of HTTP requests.\n"
    "# TYPE ghost_node_http_requests_total counter\n";
  for (const auto& [key, requests] : requests_) {
    // 別に数えず区切りの合計を使い、ヒストグラムの _count と必ずそろえる
    const std::uint64_t count = std::accumulate(
      requests.buckets.begin(), requests.buckets.end(), std::uint64_t{0}
    );
    std::format_to(
      out, "ghost_node_http_requests_total{{{}}} {}\n", request_labels(key),
      count
    );
  }
}

void Metrics::append_request_durations(std::string& text) const {
  const std::back_insert_iterator<std::string> out = std::back_inserter(text);
  text +=
    "# HELP ghost_node_http_request_duration_seconds Time from reading the "
    "first byte of a request to writing the last byte of its response.\n"
    "# TYPE ghost_node_http_request_duration_seconds histogram\n";
  for (const auto& [key, requests] : requests_) {
    const std::string labels = request_labels(key);
    std::uint64_t count = 0;
    for (std::size_t i = 0; i < kBucketCount; ++i) {
      count += requests.buckets.at(i);
      std::format_to(
        out,
        "ghost_node_http_request_duration_seconds_bucket{{{},le=\"{}\"}} "
        "{}\n",
        labels, i < kBounds.size() ? seconds_text(kBounds.at(i)) : "+Inf", count
      );
    }
    std::format_to(
      out,
      "ghost_node_http_request_duration_seconds_sum{{{}}} {}\n"
      "ghost_node_http_request_duration_seconds_count{{{}}} {}\n",
      labels, seconds_text(requests.sum), labels, count
    );
  }
}

void Metrics::append_faults(std::string& text) const {
  const std::back_insert_iterator<std::string> out = std::back_inserter(text);
  text +=
    "# HELP ghost_node_fault_injections_total Number of injected faults.\n"
    "# TYPE ghost_node_fault_injections_total counter\n";
  for (const auto& [key, count] : faults_) {
    const auto& [target, kind] = key;
    std::format_to(
      out,
      "ghost_node_fault_injections_total{{target=\"{}\",kind=\"{}\"}} {}\n",
      escape(target), kind_label(kind), count
    );
  }
}

}  // namespace ghost::metrics
