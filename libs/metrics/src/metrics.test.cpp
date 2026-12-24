#include "ghost/metrics/metrics.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace ghost::metrics {
namespace {

using std::chrono_literals::operator""h;
using std::chrono_literals::operator""ms;
using std::chrono_literals::operator""ns;
using std::chrono_literals::operator""s;
using std::chrono_literals::operator""us;

using Values = std::vector<std::string>;

const std::string kLabels = R"(method="GET",endpoint="/items",status="200")";

// 値の行のうち、名前とラベルが series と同じものの値を、出た順に返す。
// 引数を取り違えても、値が見つからずにテストが失敗するので、型を分けない
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Values values_of(const std::string& text, const std::string& series) {
  Values values;
  std::istringstream lines(text);
  for (std::string line; std::getline(lines, line);) {
    if (line.starts_with(series + " ")) {
      values.push_back(line.substr(series.size() + 1));
    }
  }
  return values;
}

std::string requests_total(const std::string& labels) {
  return "ghost_node_http_requests_total{" + labels + "}";
}

std::string bucket(const std::string& le) {
  return "ghost_node_http_request_duration_seconds_bucket{" + kLabels +
         ",le=\"" + le + "\"}";
}

const std::string kSum =
    "ghost_node_http_request_duration_seconds_sum{" + kLabels + "}";
const std::string kCount =
    "ghost_node_http_request_duration_seconds_count{" + kLabels + "}";

struct Bound {
  std::chrono::nanoseconds value;
  std::string le;
};

const std::vector<Bound> kBounds = {
    {1ms, "0.001"},  {2ms, "0.002"},  {5ms, "0.005"},  {10ms, "0.01"},
    {20ms, "0.02"},  {30ms, "0.03"},  {50ms, "0.05"},  {100ms, "0.1"},
    {150ms, "0.15"}, {200ms, "0.2"},  {300ms, "0.3"},  {500ms, "0.5"},
    {800ms, "0.8"},  {1000ms, "1"},   {1500ms, "1.5"}, {2000ms, "2"},
    {3000ms, "3"},   {3500ms, "3.5"}, {5000ms, "5"},   {10000ms, "10"},
};

// 小数点と桁の区切りが、既定と違うロケール
class CommaPunct final : public std::numpunct<char> {
 public:
  // 1 を渡し、std::locale に解放させない
  CommaPunct() : std::numpunct<char>(1) {}

 protected:
  [[nodiscard]] char do_decimal_point() const override { return ','; }
  [[nodiscard]] char do_thousands_sep() const override { return '.'; }
  [[nodiscard]] std::string do_grouping() const override { return "\3"; }
};

constexpr std::string_view kEmptyText =
    R"(# HELP ghost_node_http_requests_total Number of HTTP requests.
# TYPE ghost_node_http_requests_total counter
# HELP ghost_node_http_request_duration_seconds Time from reading the first byte of a request to writing the last byte of its response.
# TYPE ghost_node_http_request_duration_seconds histogram
# HELP ghost_node_http_connections Number of open connections.
# TYPE ghost_node_http_connections gauge
ghost_node_http_connections 0
# HELP ghost_node_http_connections_accepted_total Number of accepted connections.
# TYPE ghost_node_http_connections_accepted_total counter
ghost_node_http_connections_accepted_total 0
# HELP ghost_node_http_connections_rejected_total Number of connections closed on accept because the limit was exceeded.
# TYPE ghost_node_http_connections_rejected_total counter
ghost_node_http_connections_rejected_total 0
# HELP ghost_node_fault_injections_total Number of injected faults.
# TYPE ghost_node_fault_injections_total counter
)";

constexpr std::string_view kFullText =
    R"(# HELP ghost_node_http_requests_total Number of HTTP requests.
# TYPE ghost_node_http_requests_total counter
ghost_node_http_requests_total{method="GET",endpoint="/items/{id}",status="200"} 3
ghost_node_http_requests_total{method="POST",endpoint="/items",status="499"} 1
# HELP ghost_node_http_request_duration_seconds Time from reading the first byte of a request to writing the last byte of its response.
# TYPE ghost_node_http_request_duration_seconds histogram
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.001"} 1
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.002"} 1
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.005"} 1
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.01"} 1
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.02"} 1
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.03"} 1
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.05"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.1"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.15"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.2"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.3"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.5"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="0.8"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="1"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="1.5"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="2"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="3"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="3.5"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="5"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="10"} 2
ghost_node_http_request_duration_seconds_bucket{method="GET",endpoint="/items/{id}",status="200",le="+Inf"} 3
ghost_node_http_request_duration_seconds_sum{method="GET",endpoint="/items/{id}",status="200"} 12.0455
ghost_node_http_request_duration_seconds_count{method="GET",endpoint="/items/{id}",status="200"} 3
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.001"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.002"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.005"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.01"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.02"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.03"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.05"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.1"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.15"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.2"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.3"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.5"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="0.8"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="1"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="1.5"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="2"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="3"} 0
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="3.5"} 1
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="5"} 1
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="10"} 1
ghost_node_http_request_duration_seconds_bucket{method="POST",endpoint="/items",status="499",le="+Inf"} 1
ghost_node_http_request_duration_seconds_sum{method="POST",endpoint="/items",status="499"} 3.5
ghost_node_http_request_duration_seconds_count{method="POST",endpoint="/items",status="499"} 1
# HELP ghost_node_http_connections Number of open connections.
# TYPE ghost_node_http_connections gauge
ghost_node_http_connections 2
# HELP ghost_node_http_connections_accepted_total Number of accepted connections.
# TYPE ghost_node_http_connections_accepted_total counter
ghost_node_http_connections_accepted_total 10
# HELP ghost_node_http_connections_rejected_total Number of connections closed on accept because the limit was exceeded.
# TYPE ghost_node_http_connections_rejected_total counter
ghost_node_http_connections_rejected_total 3
# HELP ghost_node_fault_injections_total Number of injected faults.
# TYPE ghost_node_fault_injections_total counter
ghost_node_fault_injections_total{target="connection",kind="reset"} 1
ghost_node_fault_injections_total{target="database",kind="error"} 2
ghost_node_fault_injections_total{target="database",kind="timeout"} 1
)";

TEST(MetricsTest, WritesOnlyConnectionsBeforeCounting) {
  EXPECT_EQ(Metrics().to_text({}), kEmptyText);
}

TEST(MetricsTest, WritesAllMetrics) {
  Metrics metrics;
  metrics.count_request("GET", "/items/{id}", 200, 500us);
  metrics.count_request("GET", "/items/{id}", 200, 45ms);
  metrics.count_request("GET", "/items/{id}", 200, 12s);
  metrics.count_request("POST", "/items", 499, 3500ms);
  metrics.count_fault("connection", FaultKind::kReset);
  metrics.count_fault("database", FaultKind::kError);
  metrics.count_fault("database", FaultKind::kError);
  metrics.count_fault("database", FaultKind::kTimeout);
  EXPECT_EQ(metrics.to_text({.open = 2, .accepted = 10, .rejected = 3}),
            kFullText);
}

TEST(MetricsTest, OutputDoesNotDependOnCountingOrder) {
  Metrics metrics;
  metrics.count_fault("database", FaultKind::kTimeout);
  metrics.count_fault("database", FaultKind::kError);
  metrics.count_fault("connection", FaultKind::kReset);
  metrics.count_fault("database", FaultKind::kError);
  metrics.count_request("POST", "/items", 499, 3500ms);
  metrics.count_request("GET", "/items/{id}", 200, 12s);
  metrics.count_request("GET", "/items/{id}", 200, 45ms);
  metrics.count_request("GET", "/items/{id}", 200, 500us);
  EXPECT_EQ(metrics.to_text({.open = 2, .accepted = 10, .rejected = 3}),
            kFullText);
}

TEST(MetricsTest, OutputDoesNotDependOnLocale) {
  Metrics metrics;
  metrics.count_request("GET", "/items", 200, 1234567500ms);

  CommaPunct punct;
  const std::locale previous =
      std::locale::global(std::locale(std::locale::classic(), &punct));
  const std::string text = metrics.to_text({.open = 1234567});
  std::locale::global(previous);

  EXPECT_EQ(values_of(text, bucket("0.001")), Values{"0"});
  EXPECT_EQ(values_of(text, kSum), Values{"1234567.5"});
  EXPECT_EQ(values_of(text, "ghost_node_http_connections"), Values{"1234567"});
}

TEST(MetricsTest, TotalAndHistogramCountAreEqual) {
  Metrics metrics;
  for (int i = 0; i < 1000; ++i) {
    metrics.count_request("GET", "/items", 200, i * 20ms);
  }
  const std::string text = metrics.to_text({});
  EXPECT_EQ(values_of(text, requests_total(kLabels)), Values{"1000"});
  EXPECT_EQ(values_of(text, kCount), Values{"1000"});
  EXPECT_EQ(values_of(text, bucket("+Inf")), Values{"1000"});
}

TEST(MetricsTest, BoundBelongsToItsBucket) {
  std::string previous;
  for (const auto& [value, le] : kBounds) {
    SCOPED_TRACE(le);
    Metrics metrics;
    metrics.count_request("GET", "/items", 200, value);
    std::string text = metrics.to_text({});
    if (!previous.empty()) {
      EXPECT_EQ(values_of(text, bucket(previous)), Values{"0"});
    }
    EXPECT_EQ(values_of(text, bucket(le)), Values{"1"});

    metrics.count_request("GET", "/items", 200, value + 1ns);
    text = metrics.to_text({});
    EXPECT_EQ(values_of(text, bucket(le)), Values{"1"});
    EXPECT_EQ(values_of(text, bucket("+Inf")), Values{"2"});
    previous = le;
  }
}

TEST(MetricsTest, BucketsAreCumulative) {
  Metrics metrics;
  for (const auto& bound : kBounds) {
    metrics.count_request("GET", "/items", 200, bound.value);
  }
  metrics.count_request("GET", "/items", 200, 1h);
  const std::string text = metrics.to_text({});
  int expected = 0;
  for (const auto& bound : kBounds) {
    SCOPED_TRACE(bound.le);
    ++expected;
    EXPECT_EQ(values_of(text, bucket(bound.le)),
              Values{std::to_string(expected)});
  }
  EXPECT_EQ(values_of(text, bucket("+Inf")), Values{"21"});
}

TEST(MetricsTest, SumIsExact) {
  struct Case {
    std::chrono::nanoseconds first;
    std::chrono::nanoseconds second;
    std::string expected;
  };
  const std::vector<Case> cases = {
      {0ns, 0ns, "0"},
      {0ns, 1ns, "0.000000001"},
      {100ms, 200ms, "0.3"},
      {4s, 6s, "10"},
      // double で足すと、1 ナノ秒が消える大きさ
      {1000000000s, 1ns, "1000000000.000000001"},
  };
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.expected);
    Metrics metrics;
    metrics.count_request("GET", "/items", 200, test_case.first);
    metrics.count_request("GET", "/items", 200, test_case.second);
    EXPECT_EQ(values_of(metrics.to_text({}), kSum), Values{test_case.expected});
  }
}

TEST(MetricsTest, UnknownMethodsShareOneSeries) {
  Metrics metrics;
  for (const auto* method :
       {"GET", "POST", "PUT", "DELETE", "HEAD", "get", "GETX", "GE", ""}) {
    metrics.count_request(method, "/items", 200, 1ms);
  }
  const std::string text = metrics.to_text({});
  const std::string rest = R"(",endpoint="/items",status="200")";
  for (const auto* method : {"GET", "POST", "PUT", "DELETE"}) {
    SCOPED_TRACE(method);
    std::string labels = "method=\"";
    labels += method;
    labels += rest;
    EXPECT_EQ(values_of(text, requests_total(labels)), Values{"1"});
  }
  EXPECT_EQ(values_of(text, requests_total("method=\"other" + rest)),
            Values{"5"});
}

TEST(MetricsTest, SeparatesSeriesByEachLabel) {
  Metrics metrics;
  metrics.count_request("GET", "/items", 200, 1ms);
  metrics.count_request("PUT", "/items", 200, 1ms);
  metrics.count_request("GET", "unmatched", 200, 1ms);
  metrics.count_request("GET", "/items", 404, 1ms);
  const std::string text = metrics.to_text({});
  for (const auto* labels :
       {R"(method="GET",endpoint="/items",status="200")",
        R"(method="PUT",endpoint="/items",status="200")",
        R"(method="GET",endpoint="unmatched",status="200")",
        R"(method="GET",endpoint="/items",status="404")"}) {
    SCOPED_TRACE(labels);
    EXPECT_EQ(values_of(text, requests_total(labels)), Values{"1"});
  }
}

TEST(MetricsTest, EscapesLabelValues) {
  Metrics metrics;
  metrics.count_request("GET", "a\\b\"c\nd", 200, 1ms);
  metrics.count_fault("a\\b\"c\nd", FaultKind::kError);
  const std::string text = metrics.to_text({});
  const std::string labels =
      R"(method="GET",endpoint="a\\b\"c\nd",status="200")";
  EXPECT_EQ(values_of(text, requests_total(labels)), Values{"1"});
  EXPECT_EQ(values_of(text, "ghost_node_http_request_duration_seconds_count{" +
                                labels + "}"),
            Values{"1"});
  EXPECT_EQ(values_of(text, R"(ghost_node_fault_injections_total{)"
                            R"(target="a\\b\"c\nd",kind="error"})"),
            Values{"1"});
}

TEST(MetricsTest, WritesLargestConnectionCounts) {
  constexpr auto kMax = std::numeric_limits<std::uint64_t>::max();
  EXPECT_EQ(values_of(Metrics().to_text({.accepted = kMax}),
                      "ghost_node_http_connections_accepted_total"),
            Values{"18446744073709551615"});
}

}  // namespace
}  // namespace ghost::metrics
