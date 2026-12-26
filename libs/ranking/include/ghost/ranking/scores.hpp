#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/master/events.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::ranking {

// スコアの送信の結果。確定する前の値。
struct ScoreSubmission {
  std::int64_t event_id;
  // 送ったあとの自己ベスト
  std::int64_t best_score;
  // 自己ベストを更新したか。初めてのスコアも true
  bool updated;
};

// user_id のユーザーのスコアを、event のランキングに送る。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。
//
// ranking_events の行をロックし、トランザクションが終わるまで持つ。
// ロックを取った直後に wait_in_lock を 1 回だけ呼ぶ。
// 戻ってから、clock を 1 回だけ読む。
// ロックを待つ間と wait_in_lock の間に過ぎた時間も、開催期間の判定に入れる。
//
// 開催期間 (開始 <= 今 < 終了) の外なら、
// 何も変えずに 409 の event_not_active を返す。wait_in_lock は先に呼ぶ。
//
// 自己ベストより高いときだけ、スコアと達成した日時を変える。
// 同じ点以下では何も変えず、updated は false になる。
// 初めてのスコアは、0 点でも登録する。
//
// event に対応する行が ranking_events にないときは、
// データの不整合なので std::runtime_error を投げる。
[[nodiscard]] std::variant<ScoreSubmission, http::Error> submit_score(
    db::Transaction& transaction, const master::Event& event,
    std::int64_t user_id, std::int64_t score, const sim::Clock& clock,
    const std::function<void()>& wait_in_lock);

// 自分の順位。
struct MyRank {
  std::int64_t event_id;
  // スコアを送っていなければ、rank と score は nullopt
  std::optional<std::int64_t> rank;
  std::optional<std::int64_t> score;
  std::int64_t total_participants;
};

// 順位を毎回数える。
// スコアの高い順、達成した日時の早い順、user_id の小さい順で、
// 自分より上の人数に 1 を足す。
// 1 つの文で読むので、順位と人数は同じ時点の値になる。
[[nodiscard]] MyRank read_my_rank(db::Transaction& transaction,
                                  std::int64_t event_id, std::int64_t user_id);

// すべてのランキングのスコアを、初期のスコア (ranking_initial_scores) に戻す。
// 先に ranking_events の行を event_id の昇順にロックするので、
// 処理中のスコアの送信が終わってから書き換える。
void restore_scores(db::Transaction& transaction);

// トークンのユーザーのスコアを、パスの event_id のランキングに送る処理を作る。
// 注入した遅延は、ranking_events の行をロックしたまま、競合用のワーカーで待つ。
// 200 と 409 で待ち、400、401、404 では待たない。
// この 3 つでは、DB の障害も引かない。
//
// events と clock は参照を持ち続けるので、
// 処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler score_handler(const master::Events& events,
                                            const sim::Clock& clock);
server::Handler score_handler(const master::Events&& events,
                              const sim::Clock& clock) = delete;
server::Handler score_handler(const master::Events& events,
                              const sim::Clock&& clock) = delete;

// トークンのユーザーの、パスの event_id のランキングでの順位を返す処理を作る。
// 注入した遅延は、成功のときだけ、一般用のワーカーのあとで待つ。
// 400、401、404 では、DB の障害も引かない。
//
// events と clock は参照を持ち続けるので、
// 処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler my_rank_handler(const master::Events& events,
                                              const sim::Clock& clock);
server::Handler my_rank_handler(const master::Events&& events,
                                const sim::Clock& clock) = delete;
server::Handler my_rank_handler(const master::Events& events,
                                const sim::Clock&& clock) = delete;

}  // namespace ghost::ranking
