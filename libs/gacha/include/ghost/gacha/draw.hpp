#pragma once

#include <cstdint>
#include <variant>
#include <vector>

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

struct DrawnItem {
  // 付与したあとの、所持品の枠
  inventory::Slot slot;
  // 1〜5
  std::int32_t rarity;
};

// 引いた結果。
struct Drawn {
  std::int64_t gacha_id;
  // 引いた順
  std::vector<DrawnItem> items;
  // 引いたあとの残高
  wallet::Balance balance;
};

// user_id のユーザーのジェムを使って、gacha を count 回引く。
// 出たアイテムの付与と、履歴の書き込みまで行う。渡されたトランザクションの
// 中で SQL を流すだけで、確定しない。count は 1 か 10 にする。
//
// ジェムは無償のものから使い、足りない分だけ有償のものを使う。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。clock は、
// ロックを取ったあとに 1 回だけ読み、付与と履歴の日時にする。開催期間は
// 確かめないので、呼ぶ側が先に確かめる。random は、ジェムが足りるときだけ、
// 列 sim::kDrawStream から count 回引く。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - ユーザーがいない: 401 の unauthorized
// - ジェムが足りない: 422 の insufficient_gems
//
// 出たアイテムがマスターになければ std::runtime_error を投げる。
[[nodiscard]] std::variant<Drawn, http::Error> draw(
    db::Transaction& transaction, std::int64_t user_id,
    const master::Gacha& gacha, std::int64_t count, const master::Items& items,
    const sim::Clock& clock, sim::Random& random);

// パスの gacha_id のガチャを、本文の count 回引く処理を作る。
//
// Idempotency-Key があれば登録し、同じリクエストの再送には前回の応答を返す。
// 冪等性、ガチャがあるかと開催期間、ジェムの順に確かめる。開催期間は、遅延を待つ
// 前の時刻で決める。
//
// 注入した遅延は、本来の処理のトランザクションの前に、ロックの外で待つ。待つのは
// 本来の処理に進むときだけで、200 のほかに、422 の insufficient_gems でも待つ。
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
