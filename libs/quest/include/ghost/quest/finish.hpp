#pragma once

#include "ghost/master/items.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::quest {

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
