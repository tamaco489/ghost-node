#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/shop/products.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::shop {

// 形式を確かめたレシート。
struct Receipt {
  // apple か google
  std::string store;
  // 受け取ったままの値
  std::string receipt;
  std::string product_id;
  std::int64_t paid_gems;
};

// 本文を読み、レシートの形式と商品を確かめる。ストアには問い合わせない。
// - 本文、store、receipt の長さか文字が誤り: 400 の invalid_parameter
// - 最初の `:` の前が商品の ID でないか、後ろが空: 422 の invalid_receipt
[[nodiscard]] std::variant<Receipt, http::Error> parse_receipt(
    const std::string& body, const Products& products);

// 使用済みなら 409 の receipt_already_used、まだなら nullopt
// を返す。行をロックしないので、 使用済みでなくても、付与するときに 409
// になることがある。
[[nodiscard]] std::optional<http::Error> find_used(db::Transaction& transaction,
                                                   const Receipt& receipt);

// レシートを使用済みとして記録し、有償ジェムを足して、足したあとの残高を返す。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。clock は、
// ロックを取ったあとに 1 回だけ読む。
//
// 次のときは、何も変えずに Error を返す。
// - ユーザーがいない: 401 の unauthorized
// - 使用済み: 409 の receipt_already_used。同じレシートがほかで処理されて
//   いれば、確定するまで待ってから決める
[[nodiscard]] std::variant<wallet::Balance, http::Error> use_receipt(
    db::Transaction& transaction, std::int64_t user_id, const Receipt& receipt,
    const sim::Clock& clock);

// 使用済みの記録をすべて消す。付与したジェムは戻さない。確定しない。
void clear_receipts(db::Transaction& transaction);

}  // namespace ghost::shop
