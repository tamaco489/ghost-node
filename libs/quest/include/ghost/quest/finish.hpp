#pragma once

#include <cstdint>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/master/items.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::quest {

// 所持品に加えた素材と数。
struct Drop {
  std::int64_t item_id;
  std::int64_t quantity;
};

// クエストを終えた結果。
struct Finished {
  std::int64_t quest_id;
  // max_stack を超えて切り捨てた分は除く。1 つも加えなかったものは入れない
  std::vector<Drop> drops;
};

// user_id のユーザーの進行中の quest を消し、抽選した素材を所持品に加える。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。履歴には
// 書かない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。clock は、
// ロックを取ったあとに 1 回だけ読む。
//
// quest が進行中でなければ (別のクエストが進行中のときを含む)、何も変えずに
// 409 の quest_not_started を返す。
//
// 抽選は、進行中のクエストを消せたあとに、すべての候補の分をまとめて引く。
// 断ったリクエストと、そこまでに失敗したリクエストは乱数を引かないので、
// やり直しても、同じシードなら、失敗がなかったときと同じ結果になる。
// 引いたあとの付与か確定で失敗したときは、乱数の列を戻さない。やり直すと列の
// 続きを引く。引く回数は当たり外れで変わらないので、1 件ずつ終えるなら、この
// 場合も、結果はシードと抽選した順番だけで決まる。
//
// 同時に終えると、1
// 件の分の途中にほかの分が混ざることがある。どの分がどの結果に
// なるかだけでなく、素材の合計も変わりうる。
//
// ユーザーがいないか、素材がアイテムのマスターになければ std::runtime_error を
// 投げる。
[[nodiscard]] std::variant<Finished, http::Error> finish_quest(
    db::Transaction& transaction, const master::Items& items,
    std::int64_t user_id, const master::Quest& quest, const sim::Clock& clock,
    sim::Random& random);

// パスの quest_id のクエストを終える処理を作る。
// 注入した遅延は、200 と 409 で、確定したあとに待つ。400、401、404 では
// 待たない。
//
// 引数はどれも参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler finish_handler(const master::Quests& quests,
                                             const master::Items& items,
                                             const sim::Clock& clock,
                                             sim::Random& random);
server::Handler finish_handler(const master::Quests&& quests,
                               const master::Items& items,
                               const sim::Clock& clock,
                               sim::Random& random) = delete;
server::Handler finish_handler(const master::Quests& quests,
                               const master::Items&& items,
                               const sim::Clock& clock,
                               sim::Random& random) = delete;
server::Handler finish_handler(const master::Quests& quests,
                               const master::Items& items,
                               const sim::Clock&& clock,
                               sim::Random& random) = delete;

}  // namespace ghost::quest
