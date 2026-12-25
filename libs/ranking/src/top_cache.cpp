#include "ghost/ranking/top_cache.hpp"

#include <utility>

namespace ghost::ranking {
namespace {

bool is_expired(const Top& top, sim::Clock::TimePoint now) {
  // 時刻を戻したあとに、古い順位を残さないように、負も切れたとみなす
  const auto elapsed = now - top.aggregated_at;
  return elapsed < elapsed.zero() || elapsed >= kTopCacheLifetime;
}

}  // namespace

TopCache::Aggregation::Aggregation(TopCache& cache, Ticket ticket)
    : cache_(cache), ticket_(ticket) {}

TopCache::Aggregation::~Aggregation() {
  if (!completed_) {
    cache_.finish(ticket_, nullptr);
  }
}

void TopCache::Aggregation::complete(std::shared_ptr<const Top> top) {
  completed_ = true;
  cache_.finish(ticket_, std::move(top));
}

TopCache::Lookup TopCache::find(std::int64_t event_id,
                                sim::Clock::TimePoint now) {
  const std::scoped_lock lock(mutex_);
  Entry& entry = entries_[event_id];
  Lookup lookup{.top = entry.top, .aggregation = nullptr};
  if (!entry.aggregating && (!entry.top || is_expired(*entry.top, now))) {
    lookup.aggregation =
        std::make_shared<Aggregation>(*this, Ticket{event_id, generation_});
    entry.aggregating = true;
  }
  return lookup;
}

void TopCache::wait(std::int64_t event_id, server::Wake wake) {
  {
    const std::scoped_lock lock(mutex_);
    Entry& entry = entries_[event_id];
    if (entry.aggregating) {
      entry.waiting.push_back(std::move(wake));
      return;
    }
  }
  // find のあとに、集計が終わっていた
  wake();
}

void TopCache::clear() {
  const std::scoped_lock lock(mutex_);
  ++generation_;
  for (auto& [event_id, entry] : entries_) {
    entry.top = nullptr;
  }
}

void TopCache::finish(const Ticket& ticket, std::shared_ptr<const Top> top) {
  std::vector<server::Wake> waiting;
  {
    const std::scoped_lock lock(mutex_);
    Entry& entry = entries_.at(ticket.event_id);
    entry.aggregating = false;
    if (top && ticket.generation == generation_) {
      entry.top = std::move(top);
    }
    waiting.swap(entry.waiting);
  }
  for (const server::Wake& wake : waiting) {
    wake();
  }
}

}  // namespace ghost::ranking
