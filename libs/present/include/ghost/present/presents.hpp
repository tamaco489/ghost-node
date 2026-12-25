#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/present/reward.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::present {

// プレゼントの読み書き。どの関数も、渡されたトランザクションの中で SQL を
// 流すだけで、確定しない。DB の失敗では ghost::db::Error を、そのまま投げる。

// 受け取っていないプレゼント。日時はミリ秒に切り捨てる。
struct Present {
  std::int64_t id;
  Reward reward;
  std::string message;
  sim::Clock::TimePoint created_at;
  // なければ期限なし。この時刻になると、受け取れない
  std::optional<sim::Clock::TimePoint> expires_at;
};

// 応答の本文にする。id は入れない。
[[nodiscard]] nlohmann::json to_json(const Present& present);

// id、reward_type、item_id、quantity、message、created_at、expires_at の順に
// 並んだ列から作る。
[[nodiscard]] Present to_present(const db::Row& row);

// user_id のユーザーの受け取っていないプレゼントを、期限が切れたものも含めて、
// 新しい順 (created_at、id の降順) に読む。
[[nodiscard]] std::vector<Present> read_unreceived(db::Transaction& transaction,
                                                   std::int64_t user_id);

// これから作るプレゼント。
struct NewPresent {
  // quantity は、1 から 32 ビットの整数の範囲まで
  Reward reward;
  // NUL 文字を含めない
  std::string message;
  // なければ、作った時刻
  std::optional<sim::Clock::TimePoint> created_at;
  std::optional<sim::Clock::TimePoint> expires_at;
};

// user_id のユーザーに、プレゼントを 1 件足す。created_at を省いたものは now に
// する。アイテムがあるかは、呼ぶ側が先に確かめる。
void add_present(db::Transaction& transaction, std::int64_t user_id,
                 const NewPresent& present, sim::Clock::TimePoint now);

// user_id のユーザーのプレゼントを、受け取ったものも含めてすべて消し、presents
// の順に作り直す。created_at を省いたものは now にする。
// 先に auth::lock_user でユーザーの行をロックしてから呼ぶ。アイテムがあるかは、
// 呼ぶ側が先に確かめる。
void replace_presents(db::Transaction& transaction, std::int64_t user_id,
                      const std::vector<NewPresent>& presents,
                      sim::Clock::TimePoint now);

}  // namespace ghost::present
