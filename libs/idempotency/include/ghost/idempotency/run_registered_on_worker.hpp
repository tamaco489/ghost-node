#pragma once

#include "ghost/idempotency/idempotency.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::idempotency {

// 登録したキーの本来の処理を、group のワーカーで run_registered に渡し、
// 結果を応答にする。
//
// fault は、呼ぶ側が引いて遅延を待ち終えた DB の障害。
// 失敗なら、work を呼ばずに 500 の internal_error を返し、キーを消す。
[[nodiscard]] server::Step run_registered_on_worker(server::WorkerGroup group,
                                                    Attempt attempt,
                                                    sim::CallDecision fault,
                                                    Work work);

}  // namespace ghost::idempotency
