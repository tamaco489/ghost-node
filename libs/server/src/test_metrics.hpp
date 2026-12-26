#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>

// 単体テストで使う、メトリクスの出力の読み取り。
namespace ghost::server {

// ラベルごとの、リクエストの件数。
using Counts = std::map<std::string, int>;

inline Counts request_counts(const std::string& metrics) {
  constexpr std::string_view kName = "\nghost_node_http_requests_total{";
  Counts counts;
  for (std::size_t at = metrics.find(kName); at != std::string::npos;
       at = metrics.find(kName, at + 1)) {
    const std::size_t begin = at + kName.size();
    const std::size_t end = metrics.find("} ", begin);
    counts[metrics.substr(begin, end - begin)] =
      std::stoi(metrics.substr(end + 2));
  }
  return counts;
}

inline std::string labels(
  std::string_view method,
  std::string_view endpoint,
  int status
) {
  return "method=\"" + std::string(method) + "\",endpoint=\"" +
         std::string(endpoint) + "\",status=\"" + std::to_string(status) + "\"";
}

}  // namespace ghost::server
