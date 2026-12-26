#pragma once

#include <cstdint>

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

// 本文の recipe_id のレシピで、1 回合成する処理を作る。
//
// 注入した遅延は、200 と 422 で、合成のトランザクションを始める前に待つ。
// 400、401、404 では待たない。
// 待つ間は、ロックも、ワーカーも、DB の接続も使わない。
// 待つ間にユーザーが消えたら、待ったあとに 401 を返す。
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

// 本文の count の回数を、まとめて合成する処理を作る。
// 注入した遅延には、count を件数として渡す。
// ほかは synthesis_handler と同じ。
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
