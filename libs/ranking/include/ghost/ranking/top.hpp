#pragma once

#include <cstdint>

#include "ghost/db/connection.hpp"
#include "ghost/master/events.hpp"
#include "ghost/ranking/top_cache.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::ranking {

// キャッシュに持つ人数。limit の上限と既定にもなる。
inline constexpr std::int64_t kMaxTopEntries = 100;

// 上位の kMaxTopEntries 人を集計する。並び順は read_my_rank と同じ。
// clock は、スコアを読む直前に 1 回だけ読む。
[[nodiscard]] Top read_top(db::Transaction& transaction, std::int64_t event_id,
                           const sim::Clock& clock);

// パスの event_id のランキングの上位を、クエリの limit 件まで返す処理を作る。
//
// 認証、400、404 の検査のあとに cache を探す。キャッシュを返すときは、DB の
// 障害も遅延も引かない。集計し直す 1 件だけが、DB の障害を引き、集計のあとに
// 遅延を待ってから、結果を cache に入れる。その間のほかのリクエストは、
// 古いキャッシュを返し、なければ集計の終わりを待つ。
// どの待ちも、ワーカーと接続を持たない。
//
// 集計に失敗すると、集計していた 1 件だけが 500 を返す。待っていた処理は、
// 探し直し、その中の 1 件が集計する。
//
// 3 つの引数は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler top_handler(const master::Events& events,
                                          const sim::Clock& clock,
                                          TopCache& cache);
server::Handler top_handler(const master::Events&& events,
                            const sim::Clock& clock, TopCache& cache) = delete;
server::Handler top_handler(const master::Events& events,
                            const sim::Clock&& clock, TopCache& cache) = delete;

}  // namespace ghost::ranking
