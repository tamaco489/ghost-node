#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "support/http_client.hpp"

namespace ghost::scenario {

// ある時点の GET /metrics の本文。
// ほかのテストの分も数えているので、送る前と後の差を確かめる。
class MetricsSnapshot {
 public:
  // GET /metrics が 200 でなければ、例外を投げてテストを失敗にする。
  explicit MetricsSnapshot(HttpClient& admin);

  // series は `名前{ラベル="値",...}` を、/metrics に出るとおりに書く。
  // ラベルのある系列は、1 回数えるまで出ないので、なければ 0 を返す。
  // ラベルのない系列がないときと、値が整数でないときは、例外を投げる。
  [[nodiscard]] std::int64_t value(std::string_view series) const;

 private:
  std::string text_;
};

}  // namespace ghost::scenario
