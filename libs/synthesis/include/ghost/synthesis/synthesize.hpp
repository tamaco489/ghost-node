#pragma once

#include <cstdint>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/master/items.hpp"
#include "ghost/master/recipes.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::synthesis {

// 消費した素材の、全回分の合計。
struct Consumed {
  std::int64_t item_id;
  std::int64_t quantity;
};

// 合成した結果。
struct Synthesized {
  // 成功した回の分だけ、回の順に並べる。それぞれ、付与した直後の枠の状態
  std::vector<inventory::Slot> items;
  // item_id の昇順
  std::vector<Consumed> consumed;
  // 消費したあとのコイン
  std::int64_t coins;
};

// user_id のユーザーの素材とコインを使い、recipe の合成を count 回行う。
// 回ごとに成功を抽選し、成功したらアイテムを 1 個付与する。どちらでも、履歴を
// 1 行書く。失敗しても、素材とコインは戻さない。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 素材は、全回分を先に、古い枠から減らす。付与でアイテムの max_stack を超える
// 分は切り捨てる。そのときも成功とし、今の枠の状態を返す。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。clock は、
// ロックを取ったあとに 1 回だけ読む。
//
// 次のときは、何も変えず、乱数も引かずに Error を返す。上から順に確かめる。
// - ユーザーがいない: 401 の unauthorized
// - 全回分の素材が足りない: 422 の insufficient_materials
// - 全回分のコインが足りない: 422 の insufficient_coins
//
// count は 1 以上にする。できるアイテムがマスターになければ
// std::runtime_error を投げる。
[[nodiscard]] std::variant<Synthesized, http::Error> synthesize(
    db::Transaction& transaction, const master::Items& items,
    std::int64_t user_id, const master::Recipe& recipe, std::int64_t count,
    const sim::Clock& clock, sim::Random& random);

// 本文の recipe_id のレシピで、1 回合成する処理を作る。
//
// 注入した遅延は、200 と 422 で、合成のトランザクションを始める前に待つ。
// 400、401、404 では待たない。待つ間は、ロックも、ワーカーも、DB の接続も
// 使わない。待つ間にユーザーが消えたら、待ったあとに 401 を返す。
//
// 引数は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler synthesis_handler(const master::Recipes& recipes,
                                                const master::Items& items,
                                                const sim::Clock& clock,
                                                sim::Random& random);
server::Handler synthesis_handler(const master::Recipes&& recipes,
                                  const master::Items& items,
                                  const sim::Clock& clock,
                                  sim::Random& random) = delete;
server::Handler synthesis_handler(const master::Recipes& recipes,
                                  const master::Items&& items,
                                  const sim::Clock& clock,
                                  sim::Random& random) = delete;
server::Handler synthesis_handler(const master::Recipes& recipes,
                                  const master::Items& items,
                                  const sim::Clock&& clock,
                                  sim::Random& random) = delete;

// 本文の count の回数を、まとめて合成する処理を作る。注入した遅延には、count を
// 件数として渡す。ほかは synthesis_handler と同じ。
[[nodiscard]] server::Handler bulk_synthesis_handler(
    const master::Recipes& recipes, const master::Items& items,
    const sim::Clock& clock, sim::Random& random);
server::Handler bulk_synthesis_handler(const master::Recipes&& recipes,
                                       const master::Items& items,
                                       const sim::Clock& clock,
                                       sim::Random& random) = delete;
server::Handler bulk_synthesis_handler(const master::Recipes& recipes,
                                       const master::Items&& items,
                                       const sim::Clock& clock,
                                       sim::Random& random) = delete;
server::Handler bulk_synthesis_handler(const master::Recipes& recipes,
                                       const master::Items& items,
                                       const sim::Clock&& clock,
                                       sim::Random& random) = delete;

}  // namespace ghost::synthesis
