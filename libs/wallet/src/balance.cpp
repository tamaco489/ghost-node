#include "ghost/wallet/balance.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>

namespace ghost::wallet {

nlohmann::json to_json(const Balance& balance) {
  return {{"paid_gems", balance.paid_gems},
          {"free_gems", balance.free_gems},
          {"coins", balance.coins}};
}

Balance read_balance(db::Transaction& transaction, std::int64_t user_id) {
  const db::Result result = transaction.execute(
      "SELECT paid_gems, free_gems, coins FROM wallets WHERE user_id = $1",
      {user_id});
  if (result.rows.empty()) {
    throw std::runtime_error("ユーザーの通貨の行が wallets にない");
  }
  const db::Row& row = result.rows.at(0);
  return {.paid_gems = row.at(0).get<std::int64_t>(),
          .free_gems = row.at(1).get<std::int64_t>(),
          .coins = row.at(2).get<std::int64_t>()};
}

void change_balance(db::Transaction& transaction, std::int64_t user_id,
                    const BalanceChange& change) {
  if (!change.paid_gems && !change.free_gems && !change.coins) {
    return;
  }
  const db::Result result = transaction.execute(
      "UPDATE wallets SET paid_gems = COALESCE($2, paid_gems), "
      "free_gems = COALESCE($3, free_gems), coins = COALESCE($4, coins) "
      "WHERE user_id = $1",
      {user_id, change.paid_gems, change.free_gems, change.coins});
  if (result.affected_rows != 1) {
    throw std::runtime_error("ユーザーの通貨の行が wallets にない");
  }
}

void add_balance(db::Transaction& transaction, std::int64_t user_id,
                 const Income& income) {
  if (income.free_gems == 0 && income.coins == 0) {
    return;
  }
  const db::Result result = transaction.execute(
      "UPDATE wallets SET free_gems = free_gems + $2, coins = coins + $3 "
      "WHERE user_id = $1",
      {user_id, income.free_gems, income.coins});
  if (result.affected_rows != 1) {
    throw std::runtime_error("ユーザーの通貨の行が wallets にない");
  }
}

}  // namespace ghost::wallet
