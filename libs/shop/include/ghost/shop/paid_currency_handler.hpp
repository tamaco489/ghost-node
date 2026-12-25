#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/shop/products.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::shop {

// 決済代行を模擬で呼び、トークンのユーザーに有償ジェムを付与する処理を作る。
//
// 認証、本文と Idempotency-Key の形式、キーの登録、商品の順に確かめてから、
// 決済代行を呼ぶ。ここまでの失敗 (401、400、409、422、404) と、前回の応答を
// 返す再送では、決済代行を呼ばず、待たない。
//
// 決済代行の応答と、このエンドポイントに注入した遅延は、合わせて 1 回で待つ。
// 待つ間は、ワーカーと DB の接続を使わない。待ったあとは、次のようになる。
// - 決済の失敗は 502 の payment_gateway_error、タイムアウトは 504 の
//   payment_gateway_timeout。何も記録しない
// - 決済の成功は、付与、購入の記録、履歴、応答の保存を 1 つのトランザクションで
//   行う。DB の障害は、ここで引く
//
// 決済か付与に失敗したら、登録したキーを消すので、同じキーで新しい購入として
// 送り直せる。ただし、待ったあとにワーカーのキューが空いていないときと、DB に
// つながらず消せないときは、キーが処理中のまま残る。
//
// products と clock は参照を持ち続けるので、処理を登録した Server より長く
// 生かす。
[[nodiscard]] server::Handler paid_currency_handler(const Products& products,
                                                    const sim::Clock& clock);
server::Handler paid_currency_handler(const Products&& products,
                                      const sim::Clock& clock) = delete;
server::Handler paid_currency_handler(const Products& products,
                                      const sim::Clock&& clock) = delete;

}  // namespace ghost::shop
