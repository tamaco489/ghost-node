#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::admin {

// PUT /admin/latency の処理を作る。
// injection の一覧にあるエンドポイントの、遅延と、接続を切る率を変える。
// 応答は、設定したあとの値。
// injection は、処理より長く生きている必要がある。
[[nodiscard]] server::Handler latency_handler(sim::Injection& injection);

}  // namespace ghost::admin
