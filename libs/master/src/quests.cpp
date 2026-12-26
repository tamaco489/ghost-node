#include "ghost/master/quests.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <utility>

#include "ghost/db/loaded_table.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/master/basis_points.hpp"

namespace ghost::master {
namespace {

struct Rows {
  db::Result quests;
  db::Result drops;
};

// 2 つの表を同じトランザクションで読み、途中の入れ直しを見ないようにする。
Rows read_rows(db::Connection& connection) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  Rows rows{
    .quests = db::execute_on_loaded_table(
      *transaction, "SELECT id, name, stamina_cost FROM quests ORDER BY id",
      "クエストのマスターの表 (quests、quest_drops) がない"
    ),
    .drops = db::execute_on_loaded_table(
      *transaction,
      "SELECT quest_id, item_id, probability, min_quantity, "
      "max_quantity FROM quest_drops ORDER BY quest_id, item_id",
      "クエストのマスターの表 (quests、quest_drops) がない"
    )
  };
  transaction->commit();
  return rows;
}

nlohmann::json to_json(const Quest& quest) {
  nlohmann::json drops = nlohmann::json::array();
  for (const QuestDrop& drop : quest.drops) {
    drops.push_back(
      {{"item_id", drop.item_id},
       {"probability", static_cast<double>(drop.probability_basis_points) /
                         static_cast<double>(kBasisPoints)},
       {"min_quantity", drop.min_quantity},
       {"max_quantity", drop.max_quantity}}
    );
  }
  return {
    {"id", quest.id},
    {"name", quest.name},
    {"stamina_cost", quest.stamina_cost},
    {"drops", std::move(drops)}
  };
}

}  // namespace

Quests::Quests(db::Connection& connection) {
  const Rows rows = read_rows(connection);
  if (rows.quests.rows.empty()) {
    db::throw_no_data("クエストのマスター (quests) が 1 件もない");
  }
  std::unordered_map<std::int64_t, std::size_t> index;
  quests_.reserve(rows.quests.rows.size());
  for (const db::Row& row : rows.quests.rows) {
    index.emplace(row.at(0).get<std::int64_t>(), quests_.size());
    quests_.push_back(
      {.id = row.at(0).get<std::int64_t>(),
       .name = row.at(1).get<std::string>(),
       .stamina_cost = row.at(2).get<std::int32_t>(),
       .drops = {}}
    );
  }
  for (const db::Row& row : rows.drops.rows) {
    const std::unordered_map<std::int64_t, std::size_t>::iterator found =
      index.find(row.at(0).get<std::int64_t>());
    if (found == index.end()) {
      // 親のないドロップは、SQL を生成するときに弾かれている。読み飛ばす
      continue;
    }
    quests_[found->second].drops.push_back(
      {.item_id = row.at(1).get<std::int64_t>(),
       .probability_basis_points = row.at(2).get<std::int32_t>(),
       .min_quantity = row.at(3).get<std::int32_t>(),
       .max_quantity = row.at(4).get<std::int32_t>()}
    );
  }
  nlohmann::json data = nlohmann::json::array();
  for (const Quest& quest : quests_) {
    data.push_back(to_json(quest));
  }
  list_ = http::json_response(200, {{"data", std::move(data)}});
}

const Quest* Quests::find(std::int64_t id) const {
  // ID の昇順に並んでいる
  const std::vector<Quest>::const_iterator found =
    std::ranges::lower_bound(quests_, id, {}, &Quest::id);
  return found == quests_.end() || found->id != id ? nullptr : &*found;
}

server::Handler quest_list_handler(const Quests& quests) {
  return [response = quests.list_response()](
           const server::ExchangePtr& exchange
         ) -> server::Step {
    const http::Response* const body = &response;
    return server::Wait{.delay = exchange->take_delay(), .next = [body] {
                          return *body;
                        }};
  };
}

}  // namespace ghost::master
