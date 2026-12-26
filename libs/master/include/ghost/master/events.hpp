#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::master {

struct Event {
  std::int64_t id;
  std::string name;
  // ranking、raid、limited_sale のどれか
  std::string type;
  // 開催は、starts_at ちょうどから、ends_at の直前まで。
  // どちらも、ミリ秒より下は切り捨てる
  sim::Clock::TimePoint starts_at;
  sim::Clock::TimePoint ends_at;
};

// イベントのマスター。
// 起動のときに 1 回だけ読み、あとは変わらない。
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class Events {
 public:
  // events の表をすべて読む。戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Events(db::Connection& connection);

  // 開催前と終了済みも含む全件。開始時刻の昇順で、同じなら ID の昇順
  [[nodiscard]] const std::vector<Event>& events() const { return events_; }

 private:
  std::vector<Event> events_;
};

// 開催中のイベントの一覧を返す処理を作る。なければ `data` は空の配列になる。
// DB は使わない。ETag は付けない。
// 開催中かは、注入した遅延を待つ前の clock の時刻で決める。
//
// events と clock は参照を持ち続けるので、
// 処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler event_list_handler(const Events& events,
                                                 const sim::Clock& clock);
server::Handler event_list_handler(const Events&& events,
                                   const sim::Clock& clock) = delete;
server::Handler event_list_handler(const Events& events,
                                   const sim::Clock&& clock) = delete;

}  // namespace ghost::master
