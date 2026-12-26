#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/shop/products.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::shop {

// トークンのユーザーのレシートをストアで検証し、
// 有償ジェムを付与する処理を作る。
//
// 認証、本文、使用済みかを確かめてから、ストアを模擬で呼ぶ。
// ここまでの失敗 (401、400、422、409) では、ストアを呼ばず、待たない。
// ストアの応答と、このエンドポイントに注入した遅延は、合わせて 1 回で待つ。
// 待つ間は、ワーカーと DB の接続を使わない。
// ストアが失敗したら、待ったあとに 503 の store_unavailable を返す。
// 何も記録しないので、同じレシートで再送できる。
// 成功したら、レシートの記録と付与を 1 つのトランザクションで行う。
//
// products と clock は参照を持ち続けるので、
// 処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler receipt_handler(const Products& products,
                                              const sim::Clock& clock);
server::Handler receipt_handler(const Products&& products,
                                const sim::Clock& clock) = delete;
server::Handler receipt_handler(const Products& products,
                                const sim::Clock&& clock) = delete;

}  // namespace ghost::shop
