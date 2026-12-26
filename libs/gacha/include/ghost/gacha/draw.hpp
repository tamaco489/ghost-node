#pragma once

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/master/gachas.hpp"
#include "ghost/master/items.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/random.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::gacha {

// パスの gacha_id のガチャを、本文の count 回引く処理を作る。
//
// Idempotency-Key があれば登録し、同じリクエストの再送には前回の応答を返す。
// 冪等性、ガチャがあるかと開催期間、ジェムの順に確かめる。
// 開催期間は、遅延を待つ前の時刻で決める。
//
// 注入した遅延は、本来の処理のトランザクションの前に、ロックの外で待つ。
// 待つのは本来の処理に進むときだけ。
// 200 のほかに、422 の insufficient_gems でも待つ。
// 注入した DB の失敗の 500 では、障害の遅延だけを待つ。
//
// 引数は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler draw_handler(const master::Gachas& gachas,
                                           const master::Items& items,
                                           const sim::Clock& clock,
                                           sim::Random& random);
server::Handler draw_handler(const master::Gachas&& gachas,
                             const master::Items& items,
                             const sim::Clock& clock,
                             sim::Random& random) = delete;
server::Handler draw_handler(const master::Gachas& gachas,
                             const master::Items&& items,
                             const sim::Clock& clock,
                             sim::Random& random) = delete;
server::Handler draw_handler(const master::Gachas& gachas,
                             const master::Items& items,
                             const sim::Clock&& clock,
                             sim::Random& random) = delete;

}  // namespace ghost::gacha
