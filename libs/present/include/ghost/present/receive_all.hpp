#pragma once

#include "ghost/master/items.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::present {

// トークンのユーザーのプレゼントをまとめて受け取る処理を作る。
//
// 1 回で受け取るのは、古い順に 100 件まで。受け取れる件数を先に読み、件数に
// 比例する遅延を待ってから受け取る。待つ間は、ロックも、ワーカーも、DB の接続も
// 使わない。同じユーザーが同時に送ると、待った長さと受け取った件数が合わない
// ことがある。
//
// items と clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler receive_all_handler(const master::Items& items,
                                                  const sim::Clock& clock);
server::Handler receive_all_handler(const master::Items&& items,
                                    const sim::Clock& clock) = delete;
server::Handler receive_all_handler(const master::Items& items,
                                    const sim::Clock&& clock) = delete;

}  // namespace ghost::present
