#include "draw.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

namespace ghost::quest {
namespace {

constexpr int kTimes = 10'000;

master::QuestDrop drop(std::int64_t item_id, std::int32_t probability,
                       std::int32_t max_quantity) {
  return {.item_id = item_id,
          .probability_basis_points = probability,
          .min_quantity = 1,
          .max_quantity = max_quantity};
}

// 比べられる形にする。
std::vector<std::tuple<std::int64_t, std::int32_t>> draw(
    const std::vector<master::QuestDrop>& drops, sim::Random& random) {
  std::vector<std::tuple<std::int64_t, std::int32_t>> result;
  const auto items = draw_items(drops, random);
  result.reserve(items.size());
  for (const DrawnItem& item : items) {
    result.emplace_back(item.item_id, item.quantity);
  }
  return result;
}

TEST(QuestDraw, FollowsCertainProbabilities) {
  sim::Random random(1);
  const std::vector<master::QuestDrop> drops = {
      drop(1, 0, 3), drop(2, 10'000, 1), drop(3, 0, 1), drop(4, 10'000, 1)};
  const std::vector<std::tuple<std::int64_t, std::int32_t>> expected = {{2, 1},
                                                                        {4, 1}};
  for (int i = 0; i < kTimes; ++i) {
    ASSERT_EQ(draw(drops, random), expected) << i;
  }
  EXPECT_TRUE(draw({}, random).empty());
}

TEST(QuestDraw, DrawsAtGivenRateAndUniformQuantity) {
  sim::Random random(1);
  const std::vector<master::QuestDrop> drops = {
      {.item_id = 1,
       .probability_basis_points = 3000,
       .min_quantity = 2,
       .max_quantity = 4}};
  std::map<std::int32_t, int> counts;
  for (int i = 0; i < kTimes; ++i) {
    for (const auto& [item_id, quantity] : draw(drops, random)) {
      ++counts[quantity];
    }
  }
  // 2、3、4 が 1000 回ずつの見込み。シードを固定しているので、結果は変わらない
  ASSERT_EQ(counts.size(), 3U);
  for (const std::int32_t quantity : {2, 3, 4}) {
    SCOPED_TRACE(quantity);
    EXPECT_NEAR(counts[quantity], 1000, 150);
  }
}

TEST(QuestDraw, RepeatsWithSameSeed) {
  const std::vector<master::QuestDrop> drops = {drop(1, 5000, 1000),
                                                drop(2, 5000, 1000)};
  sim::Random random(7);
  const auto draw_all = [&] {
    std::vector<std::vector<std::tuple<std::int64_t, std::int32_t>>> results;
    results.reserve(20);
    for (int i = 0; i < 20; ++i) {
      results.push_back(draw(drops, random));
    }
    return results;
  };
  const auto first = draw_all();
  EXPECT_NE(draw_all(), first);
  random.reseed(7);
  EXPECT_EQ(draw_all(), first);
}

TEST(QuestDraw, MissDoesNotShiftLaterResults) {
  // 1 つ目の確率だけが違う
  const std::vector<master::QuestDrop> miss = {drop(1, 0, 1000),
                                               drop(2, 10'000, 1000)};
  const std::vector<master::QuestDrop> hit = {drop(1, 10'000, 1000),
                                              drop(2, 10'000, 1000)};
  sim::Random missing(3);
  sim::Random hitting(3);
  for (int i = 0; i < 20; ++i) {
    SCOPED_TRACE(i);
    const auto missed = draw(miss, missing);
    const auto both = draw(hit, hitting);
    ASSERT_EQ(missed.size(), 1U);
    ASSERT_EQ(both.size(), 2U);
    EXPECT_EQ(missed.at(0), both.at(1));
  }
}

}  // namespace
}  // namespace ghost::quest
