#include "ghost/sim/random.hpp"

#include <cassert>

namespace ghost::sim {
namespace {

// DOC: https://www.rfc-editor.org/rfc/rfc9923.html
std::uint64_t fnv1a64(std::string_view text) {
  std::uint64_t hash = 14695981039346656037U;
  for (const char c : text) {
    // char の符号は CPU で変わるので、符号なしにしてから広げる
    hash ^= static_cast<unsigned char>(c);
    hash *= 1099511628211U;
  }
  return hash;
}

// DOC: https://prng.di.unimi.it/splitmix64.c
std::uint64_t splitmix64(std::uint64_t x) {
  x += 0x9e3779b97f4a7c15U;
  x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9U;
  x = (x ^ (x >> 27U)) * 0x94d049bb133111ebU;
  return x ^ (x >> 31U);
}

}  // namespace

Random::Random(std::uint64_t seed) : seed_{.value = seed, .generation = 1} {}

void Random::reseed(std::uint64_t seed) {
  // 列には触らず、次に引くときに種を入れ直させる。すべての列が同時に切り替わる
  const std::scoped_lock lock(mutex_);
  seed_ = {.value = seed, .generation = seed_.generation + 1};
}

std::uint64_t Random::seed() const {
  const std::scoped_lock lock(mutex_);
  return seed_.value;
}

// 引数の順番は、数直線の並びと同じ「最小、最大」に決めている
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
std::int64_t Random::uniform(
  std::string_view name,
  std::int64_t min,
  std::int64_t max
) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  // 符号付きのままでは max - min + 1 があふれるので、符号なしで計算する
  const std::uint64_t count =
    static_cast<std::uint64_t>(max) - static_cast<std::uint64_t>(min) + 1;
  assert(min <= max);
  assert(count != 0 && count <= std::uint64_t{1} << 63U);
  // 2^64 を count で割った余り。
  // これより小さい値を捨てると、残りの個数が count の倍数になり、偏らない
  const std::uint64_t threshold = (0 - count) % count;

  const auto [stream, seed] = select(name);
  const std::scoped_lock lock(stream.mutex);
  stream.sync(seed);
  std::uint64_t value = stream.engine();
  while (value < threshold) {
    value = stream.engine();
  }
  return static_cast<std::int64_t>(
    static_cast<std::uint64_t>(min) + value % count
  );
}

double Random::fraction(std::string_view name) {
  const auto [stream, seed] = select(name);
  const std::scoped_lock lock(stream.mutex);
  stream.sync(seed);
  // 上位の 53 ビットを、0 以上 1 未満の double に誤差なく変える
  return static_cast<double>(stream.engine() >> 11U) * 0x1.0p-53;
}

bool Random::chance(std::string_view name, double rate) {
  return fraction(name) < rate;
}

void Random::Stream::sync(const Seed& seed) {
  // select のあとに reseed とほかのスレッドの引き出しが済んでいると、
  // 列の方が新しい。古いシードには戻さない
  if (generation < seed.generation) {
    engine.seed(splitmix64(seed.value ^ name_hash));
    generation = seed.generation;
  }
}

Random::Selection Random::select(std::string_view name) {
  const std::scoped_lock lock(mutex_);
  std::map<std::string, Stream, std::less<>>::iterator found =
    streams_.find(name);
  if (found == streams_.end()) {
    found = streams_.try_emplace(std::string(name), fnv1a64(name)).first;
  }
  return {.stream = found->second, .seed = seed_};
}

}  // namespace ghost::sim
