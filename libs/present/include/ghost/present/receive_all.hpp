#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/master/items.hpp"
#include "ghost/present/reward.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::present {

// 1 回で受け取る件数の上限。
inline constexpr std::int64_t kMaxReceived = 100;

// 受け取った結果。
struct Received {
  std::int64_t received_count;
  // まだ受け取っていない件数。期限が切れたものは数えない
  std::int64_t remaining_count;
  // 実際に加えた数を、種類とアイテムごとに合計したもの。1 つも加えなかった
  // ものは入れない。coins、free_gems、item (item_id の昇順) の順に並べる
  std::vector<Reward> rewards;
};

// user_id のユーザーの受け取っていないプレゼントを、古い順 (created_at、id の
// 昇順) に kMaxReceived 件まで受け取り、所持品と通貨に加える。期限が切れた
// ものは受け取らない。渡されたトランザクションの中で SQL を流すだけで、確定
// しない。
//
// アイテムの max_stack を超える分は切り捨て、プレゼントは受け取り済みにする。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。ユーザーが
// いなければ nullopt を返す。clock は、ロックを取ったあとに 1 回だけ読む。
// アイテムがマスターになければ std::runtime_error を投げる。
[[nodiscard]] std::optional<Received> receive_all(db::Transaction& transaction,
                                                  const master::Items& items,
                                                  std::int64_t user_id,
                                                  const sim::Clock& clock);

// トークンのユーザーのプレゼントをまとめて受け取る処理を作る。
//
// 受け取れる件数を先に読み、件数に比例する遅延を待ってから受け取る。待つ間は、
// ロックも、ワーカーも、DB の接続も使わない。同じユーザーが同時に送ると、
// 待った長さと受け取った件数が合わないことがある。
//
// items と clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler receive_all_handler(const master::Items& items,
                                                  const sim::Clock& clock);
server::Handler receive_all_handler(const master::Items&& items,
                                    const sim::Clock& clock) = delete;
server::Handler receive_all_handler(const master::Items& items,
                                    const sim::Clock&& clock) = delete;

}  // namespace ghost::present
