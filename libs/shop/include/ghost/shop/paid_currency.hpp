#pragma once

#include <cstdint>
#include <string>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/request_parser.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::shop {

// 購入のリクエストから読んだもの。
struct Order {
  // Idempotency-Key の値。文字と長さは、まだ確かめていない
  std::string idempotency_key;
  // 商品があるかは、まだ確かめていない
  std::string product_id;
};

// 次のときは、400 の invalid_parameter を返す。
// - Idempotency-Key がない
// - 本文が誤り
[[nodiscard]] std::variant<Order, http::Error> parse_order(
    const http::Request& request);

// 商品を確かめた購入。
struct Purchase {
  std::int64_t user_id;
  std::string product_id;
  std::int64_t paid_gems;
};

// 付与した結果。
struct GrantedPurchase {
  std::int64_t purchase_id;
  // 付与したあとの残高
  wallet::Balance balance;
};

// 有償ジェムを足し、購入の記録と履歴を書く。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。
// clock は、ロックを取ったあとに 1 回だけ読む。
//
// ユーザーがいなければ、何も変えずに 401 の unauthorized を返す。
[[nodiscard]] std::variant<GrantedPurchase, http::Error> grant_purchase(
    db::Transaction& transaction, const Purchase& purchase,
    const sim::Clock& clock);

}  // namespace ghost::shop
