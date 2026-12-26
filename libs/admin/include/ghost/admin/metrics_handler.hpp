#pragma once

#include <functional>

#include "ghost/metrics/metrics.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::admin {

// metrics を Prometheus のテキスト形式で返す処理を作る。
// 管理用のポートに登録する。
//
// connections は、呼ばれるたびに今の接続の数を返す。
// リクエストを受けるたびに、ループのスレッドで呼ばれる。
// metrics と、connections が指すものは、処理より長く生きている必要がある。
[[nodiscard]] server::Handler metrics_handler(
    const metrics::Metrics& metrics,
    std::function<metrics::ConnectionCounts()> connections);

}  // namespace ghost::admin
