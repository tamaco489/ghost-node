#include "ghost/master/login_bonus_rewards.hpp"

#include <stdexcept>
#include <string_view>

#include "ghost/db/error.hpp"
#include "ghost/master/no_data.hpp"

namespace ghost::master {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

db::Result read_rewards(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    db::Result result = transaction->execute(
        "SELECT reward_type, item_id, quantity FROM login_bonus_rewards "
        "ORDER BY day",
        {});
    transaction->commit();
    return result;
  } catch (const db::Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      throw_no_data(
          "ログインボーナスの報酬のマスターの表 (login_bonus_rewards) がない");
    }
    throw;
  }
}

}  // namespace

LoginBonusRewards::LoginBonusRewards(db::Connection& connection) {
  const db::Result result = read_rewards(connection);
  if (result.rows.empty()) {
    throw_no_data(
        "ログインボーナスの報酬のマスター (login_bonus_rewards) が 1 件もない");
  }
  // day は 1〜7 の主キーなので、件数が合えば、すべての日がある
  if (result.rows.size() != kLoginBonusCycleDays) {
    throw std::runtime_error(
        "ログインボーナスの報酬のマスター (login_bonus_rewards) に、"
        "1 日目から 7 日目までがそろっていない");
  }
  rewards_.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    rewards_.push_back({.type = row.at(0).get<std::string>(),
                        .item_id = row.at(1).get_optional<std::int64_t>(),
                        .quantity = row.at(2).get<std::int32_t>()});
  }
}

}  // namespace ghost::master
