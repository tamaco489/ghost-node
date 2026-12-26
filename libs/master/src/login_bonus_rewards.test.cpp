#include "ghost/master/login_bonus_rewards.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "test_master.hpp"

namespace ghost::master {
namespace {

TEST(MasterLoginBonusRewards, RequiresEveryDay) {
  EXPECT_EQ(load_failure<LoginBonusRewards>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}})),
            "ログインボーナスの報酬のマスター (login_bonus_rewards) が "
            "1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure<LoginBonusRewards>(
                FakeConnection(db::Error("failed", "42P01", false))),
            "ログインボーナスの報酬のマスターの表 (login_bonus_rewards) が"
            "ない。just db-load all でデータを入れてから、もう一度起動する");
  const db::Row row{"coins", std::optional<std::int64_t>(), 1};
  EXPECT_EQ(load_failure<LoginBonusRewards>(FakeConnection(
                std::vector<std::vector<db::Row>>{std::vector(6, row)})),
            "ログインボーナスの報酬のマスター (login_bonus_rewards) に、"
            "1 日目から 7 日目までがそろっていない");
}

}  // namespace
}  // namespace ghost::master
