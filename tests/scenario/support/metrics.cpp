#include "support/metrics.hpp"

#include <charconv>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace ghost::scenario {

MetricsSnapshot::MetricsSnapshot(HttpClient& admin) {
  HttpResponse response = admin.get("/metrics");
  if (response.status != 200) {
    throw std::runtime_error("GET /metrics が 200 ではない: " +
                             std::to_string(response.status));
  }
  text_ = std::move(response.body);
}

std::int64_t MetricsSnapshot::value(std::string_view series) const {
  const std::string prefix = std::string(series) + " ";
  std::istringstream lines(text_);
  for (std::string line; std::getline(lines, line);) {
    if (!line.starts_with(prefix)) {
      continue;
    }
    std::int64_t value = 0;
    const char* end = line.data() + line.size();
    const auto [last, error] =
        std::from_chars(line.data() + prefix.size(), end, value);
    if (error != std::errc() || last != end) {
      throw std::runtime_error("整数ではない: " + line);
    }
    return value;
  }
  if (series.find('{') == std::string_view::npos) {
    throw std::runtime_error("/metrics にない: " + std::string(series));
  }
  return 0;
}

}  // namespace ghost::scenario
