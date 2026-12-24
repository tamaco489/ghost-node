#include "ghost/admin/metrics_handler.hpp"

#include <utility>

#include "ghost/http/response_writer.hpp"

namespace ghost::admin {

// DOC: https://prometheus.io/docs/instrumenting/exposition_formats/
server::Handler metrics_handler(
    const metrics::Metrics& metrics,
    std::function<metrics::ConnectionCounts()> connections) {
  return [&metrics, connections = std::move(connections)](
             const server::ExchangePtr& /*exchange*/) {
    return http::Response{.content_type = "text/plain; version=0.0.4",
                          .body = metrics.to_text(connections())};
  };
}

}  // namespace ghost::admin
