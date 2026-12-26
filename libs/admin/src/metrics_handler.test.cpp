#include "ghost/admin/metrics_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <variant>

#include "ghost/http/response_writer.hpp"

namespace ghost::admin {
namespace {

using std::chrono::milliseconds;

TEST(MetricsHandler, ReturnsCurrentValuesAsPrometheusText) {
  metrics::Metrics metrics;
  metrics::ConnectionCounts counts;
  const server::Handler handler =
    metrics_handler(metrics, [&counts] { return counts; });
  const auto exchange = std::make_shared<const server::Exchange>();

  // 作ったあとに変わった値も、そのつど読む
  for (int i = 1; i <= 2; ++i) {
    SCOPED_TRACE(i);
    metrics.count_request("GET", "/items/{id}", 200, milliseconds{1});
    ++counts.accepted;
    const server::Step step = handler(exchange);
    const auto* response = std::get_if<http::Response>(&step.action);
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(response->content_type, "text/plain; version=0.0.4");
    EXPECT_EQ(response->body, metrics.to_text(counts));
  }
}

}  // namespace
}  // namespace ghost::admin
