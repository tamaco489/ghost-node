#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "ghost/http/error.hpp"
#include "ghost/master/recipes.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::synthesis {

// DB を使わずに決まる、合成の規則。

// 2 つの API の違い。
enum class Kind : std::uint8_t { kSingle, kBulk };

struct Request {
  std::int64_t recipe_id;
  // 合成する回数。kSingle では 1
  std::int64_t count;
};

// 本文を読む。正しくなければ、400 の invalid_parameter を返す。
[[nodiscard]] std::variant<Request, http::Error> parse_request(
    std::string_view text, Kind kind);

// ユーザーが持っている数。
struct Owned {
  // recipe.materials と同じ順に並べた、素材の数
  std::vector<std::int64_t> materials;
  std::int64_t coins;
};

// 消費した素材の、全回分の合計。
struct Consumed {
  std::int64_t item_id;
  std::int64_t quantity;
};

// count 回分の素材とコインがあるかを確かめる。
// 足りなければ、422 の insufficient_materials か insufficient_coins を返す。
// 両方足りなければ、素材のほうを返す。
// count は 1 以上にする。
[[nodiscard]] std::optional<http::Error> find_shortage(
    const master::Recipe& recipe, std::int64_t count, const Owned& owned);

// 1 回分の成功を抽選する。
// 0〜9999 の整数を引き、万分率の成功率より小さければ成功にする。
// 成功率によらず、乱数を必ず 1 回引く。
[[nodiscard]] bool draw_success(const master::Recipe& recipe,
                                sim::Random& random);

}  // namespace ghost::synthesis
