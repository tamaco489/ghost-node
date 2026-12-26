#include "rules.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ghost::synthesis {
namespace {

constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();

master::Recipe make_recipe() {
  return {
    .id = 3,
    .output_item_id = 1002,
    .coins_cost = 100,
    .success_rate_basis_points = 5000,
    .materials = {
      {.item_id = 3001, .quantity = 10}, {.item_id = 3002, .quantity = 2}
    }
  };
}

// 読めなければ、エラーの code。読めれば `番号x回数`。
std::string parse(const std::string& text, Kind kind) {
  const std::variant<Request, http::Error> parsed = parse_request(text, kind);
  if (const auto* error = std::get_if<http::Error>(&parsed)) {
    EXPECT_EQ(error->status, 400);
    return error->code;
  }
  const auto& request = std::get<Request>(parsed);
  return std::to_string(request.recipe_id) + "x" +
         std::to_string(request.count);
}

// 足りれば空の文字列。足りなければ、エラーの code。
std::string shortage(
  const master::Recipe& recipe,
  std::int64_t count,
  const Owned& owned
) {
  const std::optional<http::Error> error = find_shortage(recipe, count, owned);
  if (!error) {
    return "";
  }
  EXPECT_EQ(error->status, 422);
  return error->code;
}

std::vector<bool> draw(int rate, sim::Random& random, int count) {
  master::Recipe recipe = make_recipe();
  recipe.success_rate_basis_points = rate;
  std::vector<bool> results;
  results.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    results.push_back(draw_success(recipe, random));
  }
  return results;
}

TEST(SynthesisRules, ReadsRecipeId) {
  EXPECT_EQ(parse(R"({"recipe_id":1})", Kind::kSingle), "1x1");
  EXPECT_EQ(
    parse(R"({"recipe_id":9223372036854775807})", Kind::kSingle),
    "9223372036854775807x1"
  );
  // 1 回の合成では count を読まず、ほかの知らない項目と同じように無視する
  EXPECT_EQ(parse(R"({"recipe_id":1,"count":99})", Kind::kSingle), "1x1");
  for (const std::string text :
       {"{}", R"({"recipe_id":0})", R"({"recipe_id":"1"})"}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(parse(text, Kind::kSingle), "invalid_parameter");
  }
}

TEST(SynthesisRules, LimitsCount) {
  EXPECT_EQ(parse(R"({"recipe_id":2,"count":1})", Kind::kBulk), "2x1");
  EXPECT_EQ(parse(R"({"recipe_id":2,"count":20})", Kind::kBulk), "2x20");
  for (const std::string text :
       {R"({"recipe_id":2})", R"({"recipe_id":2,"count":0})",
        R"({"recipe_id":2,"count":21})", R"({"recipe_id":0,"count":1})",
        R"({"count":1})"}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(parse(text, Kind::kBulk), "invalid_parameter");
  }
}

TEST(SynthesisRules, RequiresEverythingForAllCounts) {
  const master::Recipe recipe = make_recipe();
  EXPECT_EQ(shortage(recipe, 1, {.materials = {10, 2}, .coins = 100}), "");
  EXPECT_EQ(shortage(recipe, 20, {.materials = {200, 40}, .coins = 2000}), "");
  EXPECT_EQ(
    shortage(recipe, 20, {.materials = {199, 40}, .coins = 2000}),
    "insufficient_materials"
  );
  EXPECT_EQ(
    shortage(recipe, 20, {.materials = {200, 39}, .coins = 2000}),
    "insufficient_materials"
  );
  EXPECT_EQ(
    shortage(recipe, 20, {.materials = {200, 40}, .coins = 1999}),
    "insufficient_coins"
  );
  // 両方足りなければ、素材のほうにする
  EXPECT_EQ(
    shortage(recipe, 1, {.materials = {10, 1}, .coins = 0}),
    "insufficient_materials"
  );
}

TEST(SynthesisRules, DoesNotOverflow) {
  master::Recipe recipe = make_recipe();
  recipe.materials = {
    {.item_id = 3001, .quantity = std::numeric_limits<std::int32_t>::max()}
  };
  recipe.coins_cost = kMax;
  EXPECT_EQ(
    shortage(recipe, 2, {.materials = {4'294'967'293}, .coins = kMax}),
    "insufficient_materials"
  );
  EXPECT_EQ(
    shortage(recipe, 2, {.materials = {4'294'967'294}, .coins = kMax}),
    "insufficient_coins"
  );
  EXPECT_EQ(
    shortage(recipe, 1, {.materials = {4'294'967'294}, .coins = kMax}), ""
  );
}

TEST(SynthesisRules, FollowsSuccessRate) {
  sim::Random random;
  EXPECT_EQ(draw(0, random, 1000), std::vector<bool>(1000, false));
  EXPECT_EQ(draw(10000, random, 1000), std::vector<bool>(1000, true));
}

TEST(SynthesisRules, SucceedsWhenRollIsBelowRate) {
  sim::Random reference(7);
  sim::Random random(7);
  for (int i = 0; i < 100; ++i) {
    SCOPED_TRACE(i);
    const auto roll =
      static_cast<int>(reference.uniform(sim::kDrawStream, 0, 9999));
    // 成功率が引いた値と同じなら失敗、1 大きければ成功
    const int above = i % 2;
    EXPECT_EQ(draw(roll + above, random, 1), std::vector<bool>{above == 1});
  }
}

TEST(SynthesisRules, DrawsSameResultsForSameSeed) {
  sim::Random first(7);
  sim::Random second(7);
  const std::vector<bool> expected = draw(5000, first, 100);
  EXPECT_EQ(draw(5000, second, 100), expected);
  // 成功率が 0 や 1 でも引くので、そのあとの結果はずれない
  first.reseed(7);
  draw(0, first, 10);
  draw(10000, first, 10);
  EXPECT_EQ(
    draw(5000, first, 80),
    std::vector<bool>(expected.begin() + 20, expected.end())
  );
}

}  // namespace
}  // namespace ghost::synthesis
