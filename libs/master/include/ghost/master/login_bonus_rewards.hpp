#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ghost/db/connection.hpp"

namespace ghost::master {

// 報酬が一巡する日数。
inline constexpr std::size_t kLoginBonusCycleDays = 7;

// ログインボーナスの 1 日分の報酬。
struct LoginBonusReward {
  // item、free_gems、coins のどれか
  std::string type;
  // type が item のときだけ値がある
  std::optional<std::int64_t> item_id;
  std::int32_t quantity;
};

// ログインボーナスの報酬のマスター。
// 起動のときに 1 回だけ読み、あとは変わらない。
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class LoginBonusRewards {
 public:
  // login_bonus_rewards の表をすべて読む。戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // 一部の日だけがないときも、同じ std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit LoginBonusRewards(db::Connection& connection);

  // 1 日目から順に並べた、kLoginBonusCycleDays 日分
  [[nodiscard]] const std::vector<LoginBonusReward>& rewards() const {
    return rewards_;
  }

 private:
  std::vector<LoginBonusReward> rewards_;
};

}  // namespace ghost::master
