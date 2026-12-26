#pragma once

#include "ghost/ranking/top_cache.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::admin {

// POST /admin/reset の処理を作る。targets で選んだものを初期状態に戻す。
// targets を省略するか、本文がなければ、すべてを戻す。
//
// - limited_items: 限定アイテムの現在の値と、予約と購入の記録
// - guilds: ギルドのメンバーを消し、人数と共有のコインを初期値に戻す。
//   定員は戻さない
// - friend_requests: フレンド申請をすべて消す。フレンドの関係は変えない
// - raids: レイドの両方の HP を初期値に戻し、攻撃と討伐の記録
// - rankings: ランキングのスコアを、初期のスコアから写し直し、
//   上位の一覧のキャッシュを消す
// - rooms: すべてのルームと参加者を消す
// - receipts: 使用済みのレシートの記録。付与した通貨は戻さない
// - idempotency: Idempotency-Key の記録。処理中のものも消す
// - clock: clock を実時間に戻す
// - random: random を既定のシードの初めからにする
// - latency: injection のすべてのエンドポイントを既定値に戻す
// - faults: injection のすべての呼び出し先を既定値に戻し、
//   必ず失敗させる残りの回数を 0 にする
//
// DB の変更を確定してから、ほかを戻す。DB で失敗したら、何も戻さない。
// 4 つの引数は、処理より長く生きている必要がある。
[[nodiscard]] server::Handler reset_handler(sim::AdjustableClock& clock,
                                            sim::Random& random,
                                            sim::Injection& injection,
                                            ranking::TopCache& ranking_cache);

}  // namespace ghost::admin
