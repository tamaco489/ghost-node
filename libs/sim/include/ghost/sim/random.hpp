#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <string_view>

namespace ghost::sim {

// 抽選 (ガチャなど) に使う列の名前。遅延と失敗の列とは分ける。
inline constexpr std::string_view kDrawStream = "draw";

// シードで結果が決まる乱数。
// 名前ごとに別の列を持ち、ある列を引いても、ほかの列の結果は変わらない。
// どの関数も、複数のスレッドから同時に呼べる。
//
// 列は初めて引いたときに作り、消さない。
// 名前には種類の決まったものだけを使い、
// リクエストの値など、際限なく増えるものを入れない。
class Random {
 public:
  static constexpr std::uint64_t kDefaultSeed = 42;

  explicit Random(std::uint64_t seed = kDefaultSeed);

  // すべての列を、新しいシードの初めからにする。
  void reseed(std::uint64_t seed);

  // 最後に入れたシード。どの列も進めない。
  [[nodiscard]] std::uint64_t seed() const;

  // 列 name から、min 以上 max 以下の整数を偏りなく引く。
  // min <= max と、max - min + 1 が 2^63 以下であることは、呼ぶ側が守る。
  [[nodiscard]] std::int64_t uniform(std::string_view name, std::int64_t min,
                                     std::int64_t max);

  // 列 name から 1 回引き、0 以上 1 未満の値を返す。
  // 1 回の結果を、複数の率に分けて使うときに呼ぶ。
  [[nodiscard]] double fraction(std::string_view name);

  // 列 name から 1 回引き、rate (0〜1) の割合で true を返す。
  // rate が 0 や 1 でも引くので、率を変えても、その後の列はずれない。
  [[nodiscard]] bool chance(std::string_view name, double rate);

 private:
  // 何回目のシードかを generation で表す
  struct Seed {
    std::uint64_t value;
    std::uint64_t generation;
  };

  struct Stream {
    explicit Stream(std::uint64_t hash) : name_hash(hash) {}

    // mutex を持ったまま呼ぶ。引く前に、seed の列に合わせる
    void sync(const Seed& seed);

    const std::uint64_t name_hash;
    std::mutex mutex;
    // engine の種にした Seed の generation。0 は、まだ種を入れていない
    std::uint64_t generation = 0;
    std::mt19937_64 engine;
  };

  struct Selection {
    Stream& stream;
    Seed seed;
  };

  Selection select(std::string_view name);

  // seed_ と、streams_ への追加と検索を守る。
  // これを持ったまま Stream の mutex を取らない。その逆もしない
  mutable std::mutex mutex_;
  Seed seed_;
  // std::map の要素は、ほかの要素を足しても動かない
  std::map<std::string, Stream, std::less<>> streams_;
};

}  // namespace ghost::sim
