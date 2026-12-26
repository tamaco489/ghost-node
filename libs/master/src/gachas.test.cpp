#include "ghost/master/gachas.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "test_master.hpp"

namespace ghost::master {
namespace {

TEST(MasterGachas, ReadsGachasWithItems) {
  FakeConnection connection(
    std::vector<std::vector<db::Row>>{
      {{std::int64_t{1}, at("2026-01-01T00:00:00Z"),
        db::Timestamp(at("2026-02-01T00:00:00.001Z")) +
          std::chrono::microseconds{999},
        std::int64_t{300}, std::int64_t{3000}}},
      {{std::int64_t{1}, std::int64_t{1001}, 9999},
       {std::int64_t{1}, std::int64_t{1002}, 1},
       // 親のない中身は、読み飛ばす
       {std::int64_t{9}, std::int64_t{1003}, 1}}
    }
  );
  const Gachas gachas(connection);
  const Gacha* gacha = gachas.find(1);
  ASSERT_NE(gacha, nullptr);
  EXPECT_EQ(gacha->id, 1);
  EXPECT_EQ(gacha->starts_at, at("2026-01-01T00:00:00Z"));
  EXPECT_EQ(gacha->ends_at, at("2026-02-01T00:00:00.001Z"));
  EXPECT_EQ(gacha->price_single, 300);
  EXPECT_EQ(gacha->price_ten, 3000);
  ASSERT_EQ(gacha->items.size(), 2U);
  EXPECT_EQ(gacha->items.at(0).item_id, 1001);
  EXPECT_EQ(gacha->items.at(0).probability_basis_points, 9999);
  EXPECT_EQ(gacha->items.at(1).item_id, 1002);
  EXPECT_EQ(gachas.find(9), nullptr);
}

TEST(MasterGachas, GuidesToLoadDataWhenDataIsMissing) {
  EXPECT_EQ(
    load_failure<Gachas>(
      FakeConnection(std::vector<std::vector<db::Row>>{{}, {}})
    ),
    "ガチャのマスター (gachas) が 1 件もない。"
    "just db-load all でデータを入れてから、もう一度起動する"
  );
  EXPECT_EQ(
    load_failure<Gachas>(FakeConnection(db::Error("failed", "42P01", false))),
    "ガチャのマスターの表 (gachas、gacha_items) がない。"
    "just db-load all でデータを入れてから、もう一度起動する"
  );
  const sim::Clock::TimePoint time = at("2026-01-01T00:00:00Z");
  for (const int probability : {9999, 10001}) {
    SCOPED_TRACE(probability);
    EXPECT_EQ(
      load_failure<Gachas>(FakeConnection(
        std::vector<std::vector<db::Row>>{
          {{std::int64_t{1}, time, time, std::int64_t{300},
            std::int64_t{3000}}},
          {{std::int64_t{1}, std::int64_t{1001}, probability}}
        }
      )),
      "ガチャの中身 (gacha_items) の確率の合計が 10000 にならない。"
      "just db-load all でデータを入れてから、もう一度起動する"
    );
  }
}

}  // namespace
}  // namespace ghost::master
