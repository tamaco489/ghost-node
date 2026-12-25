#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::admin {

// PUT /admin/faults の処理を作る。injection の一覧にある呼び出し先の、遅延、
// 失敗とタイムアウトの率、必ず失敗させる回数を変え、設定したあとの値を返す。
// 省いた項目は変えない。
// injection は、処理より長く生きている必要がある。
[[nodiscard]] server::Handler fault_handler(sim::Injection& injection);

}  // namespace ghost::admin
