#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::ranking {

struct TopEntry {
  std::int64_t user_id;
  std::string name;
  std::int64_t score;
};

// ランキングの上位を集計した結果。
struct Top {
  std::int64_t event_id;
  sim::Clock::TimePoint aggregated_at;
  // 順位の順
  std::vector<TopEntry> entries;
};

// 集計からこの長さがたつと、キャッシュは切れる。
inline constexpr std::chrono::seconds kTopCacheLifetime{30};

// イベントごとの、上位の集計の結果のキャッシュ。
// 集計するのは、イベントごとに同時に 1 件だけにする。
//
// どの関数も、複数のスレッドから同時に呼べる。
// 集計していたリクエストが、ワーカーのスレッドで捨てられることがあるため。
class TopCache {
 public:
  // どの集計の役目か。
  struct Ticket {
    std::int64_t event_id;
    // 役目を渡したときまでに、clear が呼ばれた回数
    std::uint64_t generation;
  };

  // 集計する役目。complete を呼ばずに壊すと、失敗とみなす。
  // どちらでも役目を返し、待っている処理をすべて起こす。
  // TopCache より先に壊す。
  class Aggregation {
   public:
    Aggregation(TopCache& cache, Ticket ticket);
    ~Aggregation();

    Aggregation(const Aggregation&) = delete;
    Aggregation& operator=(const Aggregation&) = delete;
    Aggregation(Aggregation&&) = delete;
    Aggregation& operator=(Aggregation&&) = delete;

    // 結果をキャッシュに入れる。
    // 役目を受け取ったあとに clear が呼ばれていれば、入れない。
    // 1 回だけ呼ぶ。
    void complete(std::shared_ptr<const Top> top);

   private:
    TopCache& cache_;
    const Ticket ticket_;
    bool completed_ = false;
  };

  struct Lookup {
    // 切れていても入れる。なければ nullptr
    std::shared_ptr<const Top> top;
    // 値があれば、受け取った側が集計し直す
    std::shared_ptr<Aggregation> aggregation;
  };

  // キャッシュを探す。
  // ないか切れていて、だれも集計していなければ、集計する役目を渡す。
  // aggregated_at からの経過が、負か kTopCacheLifetime 以上なら、
  // 切れたとみなす。
  // どちらも nullptr なら、wait で集計の終わりを待ってから、もう一度探す。
  [[nodiscard]] Lookup find(std::int64_t event_id, sim::Clock::TimePoint now);

  // 集計が終わるか失敗したら wake を呼ぶ。
  // だれも集計していなければ、すぐに呼ぶ。
  void wait(std::int64_t event_id, server::Wake wake);

  // すべてのイベントのキャッシュを消す。集計の途中の結果も、入らなくなる。
  // 待っている処理は、その集計が終わるまで待ち続ける。
  void clear();

 private:
  struct Entry {
    std::shared_ptr<const Top> top;
    bool aggregating = false;
    std::vector<server::Wake> waiting;
  };

  // top が nullptr なら、失敗
  void finish(const Ticket& ticket, std::shared_ptr<const Top> top);

  std::mutex mutex_;
  // ここから 2 つは mutex_ で守る
  std::map<std::int64_t, Entry> entries_;
  // clear を呼ぶたびに増やす
  std::uint64_t generation_ = 0;
};

}  // namespace ghost::ranking
