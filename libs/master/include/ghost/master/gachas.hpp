#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/master/basis_points.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::master {

// 1 つのガチャの、確率 (万分率) の合計。
inline constexpr std::int32_t kGachaProbabilityTotal = kBasisPoints;

// ガチャから出るアイテム。
struct GachaItem {
  std::int64_t item_id;
  // 万分率 (0〜10000)
  std::int32_t probability_basis_points;
};

struct Gacha {
  std::int64_t id;
  // 開催は、starts_at ちょうどから、ends_at の直前まで。
  // どちらも、ミリ秒より下は切り捨てる
  sim::Clock::TimePoint starts_at;
  sim::Clock::TimePoint ends_at;
  // 1 回引くときと、10 回引くときの合計の価格。0 は無料
  std::int64_t price_single;
  std::int64_t price_ten;
  // item_id の昇順。確率の合計は kGachaProbabilityTotal になる
  std::vector<GachaItem> items;
};

// ガチャのマスター。
// 起動のときに 1 回だけ読み、あとは変わらない。
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class Gachas {
 public:
  // gachas と gacha_items の表をすべて読む。
  // 戻ったあとは、connection を使わない。
  //
  // 表がないとき、1 件もないとき、確率の合計が合わないガチャがあるときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Gachas(db::Connection& connection);

  // 開催前と終了済みのものも返す。
  // ガチャがなければ nullptr。
  // 指す先は、この Gachas を壊すまで変わらない。
  [[nodiscard]] const Gacha* find(std::int64_t id) const;

 private:
  std::unordered_map<std::int64_t, Gacha> gachas_;
};

}  // namespace ghost::master
