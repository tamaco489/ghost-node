#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "ghost/master/items.hpp"
#include "ghost/master/quests.hpp"
#include "test_worker.hpp"

namespace ghost::admin {

// 1 個ずつ別の枠になる 1001 と、99 個まで重ねられる 4001 だけのマスター。
inline master::Items make_items() {
  FakeConnection connection([](const std::string& /*sql*/) {
    const db::Value none = std::optional<std::int32_t>();
    return db::Result{
      .rows = {
        {std::int64_t{1001}, "鉄の剣", "weapon", 3, 1, none},
        {std::int64_t{4001}, "水薬", "consumable", 1, 99, 10}
      }
    };
  });
  return master::Items(connection);
}

// 素材を落とさない、クエスト 10 だけのマスター。
inline master::Quests make_quests() {
  FakeConnection connection([](const std::string& sql) {
    if (sql.find("FROM quest_drops") != std::string::npos) {
      return db::Result{};
    }
    return db::Result{.rows = {{std::int64_t{10}, "草原", 5}}};
  });
  return master::Quests(connection);
}

}  // namespace ghost::admin
