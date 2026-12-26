#include "support/metrics.hpp"

#include <gtest/gtest.h>

#include "support/http_client.hpp"
#include "support/scenario_test.hpp"

namespace ghost::scenario {
namespace {

using Metrics = ScenarioTest;

constexpr const char* kHealthRequests =
  R"(ghost_node_http_requests_total{method="GET",endpoint="/v1/health",status="200"})";
constexpr const char* kUnmatchedRequests =
  R"(ghost_node_http_requests_total{method="GET",endpoint="unmatched",status="404"})";
constexpr const char* kAcceptedConnections =
  "ghost_node_http_connections_accepted_total";

TEST_F(Metrics, CountsRequestsAndConnectionsOnLoadPort) {
  HttpClient admin = admin_client();
  HttpClient load = load_client();

  const MetricsSnapshot before(admin);
  EXPECT_EQ(load.get("/v1/health").status, 200);
  EXPECT_EQ(load.get("/v1/health").status, 200);
  EXPECT_EQ(load.get("/none").status, 404);
  const MetricsSnapshot after(admin);

  EXPECT_EQ(after.value(kHealthRequests) - before.value(kHealthRequests), 2);
  EXPECT_EQ(
    after.value(kUnmatchedRequests) - before.value(kUnmatchedRequests), 1
  );
  // 3 回とも、同じ接続で送る
  EXPECT_EQ(
    after.value(kAcceptedConnections) - before.value(kAcceptedConnections), 1
  );
}

TEST_F(Metrics, DoesNotCountAdminPort) {
  HttpClient admin = admin_client();

  const MetricsSnapshot before(admin);
  // 接続の数も見るので、admin とは別の新しい接続で送る
  const HttpResponse response = admin_client().get("/none");
  EXPECT_EQ(response.status, 404);
  EXPECT_EQ(response.new_connections, 1);
  const MetricsSnapshot after(admin);

  EXPECT_EQ(after.value(kUnmatchedRequests), before.value(kUnmatchedRequests));
  EXPECT_EQ(
    after.value(kAcceptedConnections), before.value(kAcceptedConnections)
  );
}

}  // namespace
}  // namespace ghost::scenario
