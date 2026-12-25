#include "rules.hpp"

#include <cstddef>
#include <limits>
#include <string>
#include <utility>

#include "ghost/http/json_body.hpp"

namespace ghost::synthesis {
namespace {

constexpr std::int64_t kMaxCount = 20;
constexpr double kBasisPointsPerUnit = 10000.0;
// 乱数の列の名前
constexpr std::string_view kRandomStream = "synthesis";

}  // namespace

std::variant<Request, http::Error> parse_request(std::string_view text,
                                                 Kind kind) {
  http::JsonBody body(text);
  const auto recipe_id = body.required_integer(
      "recipe_id", 1, std::numeric_limits<std::int64_t>::max());
  const auto count =
      kind == Kind::kBulk ? body.required_integer("count", 1, kMaxCount) : 1;
  if (auto error = body.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  return Request{.recipe_id = recipe_id, .count = count};
}

std::optional<http::Error> find_shortage(const master::Recipe& recipe,
                                         std::int64_t count,
                                         const Owned& owned) {
  for (std::size_t i = 0; i < recipe.materials.size(); ++i) {
    const auto& [item_id, quantity] = recipe.materials.at(i);
    const std::int64_t required = quantity * count;
    if (owned.materials.at(i) < required) {
      return http::Error{
          .status = 422,
          .code = "insufficient_materials",
          .message = "item " + std::to_string(item_id) + " requires " +
                     std::to_string(required) + ", but only " +
                     std::to_string(owned.materials.at(i)) + " are owned"};
    }
  }
  // 掛けると 64 ビットを超えうるので、割って比べる
  if (recipe.coins_cost > owned.coins / count) {
    return http::Error{.status = 422,
                       .code = "insufficient_coins",
                       .message = std::to_string(recipe.coins_cost) +
                                  " coins x " + std::to_string(count) +
                                  " are required, but only " +
                                  std::to_string(owned.coins) + " are owned"};
  }
  return std::nullopt;
}

bool draw_success(const master::Recipe& recipe, sim::Random& random) {
  return random.chance(kRandomStream,
                       static_cast<double>(recipe.success_rate_basis_points) /
                           kBasisPointsPerUnit);
}

}  // namespace ghost::synthesis
