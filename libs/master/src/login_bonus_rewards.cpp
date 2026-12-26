#include "ghost/master/login_bonus_rewards.hpp"

#include <memory>
#include <stdexcept>

#include "ghost/db/loaded_table.hpp"

namespace ghost::master {
namespace {

db::Result read_rewards(db::Connection& connection) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  db::Result result = db::execute_on_loaded_table(
    *transaction,
    "SELECT reward_type, item_id, quantity FROM login_bonus_rewards "
    "ORDER BY day",
    "ログインボーナスの報酬のマスターの表 (login_bonus_rewards) がない"
  );
  transaction->commit();
  return result;
}

}  // namespace

LoginBonusRewards::LoginBonusRewards(db::Connection& connection) {
  const db::Result result = read_rewards(connection);
  if (result.rows.empty()) {
    db::throw_no_data(
      "ログインボーナスの報酬のマスター (login_bonus_rewards) が 1 件もない"
    );
  }
  // day は 1〜7 の主キーなので、件数が合えば、すべての日がある
  if (result.rows.size() != kLoginBonusCycleDays) {
    throw std::runtime_error(
      "ログインボーナスの報酬のマスター (login_bonus_rewards) に、"
      "1 日目から 7 日目までがそろっていない"
    );
  }
  rewards_.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    rewards_.push_back(
      {.type = row.at(0).get<std::string>(),
       .item_id = row.at(1).get_optional<std::int64_t>(),
       .quantity = row.at(2).get<std::int32_t>()}
    );
  }
}

}  // namespace ghost::master
