#include "ghost/user/stamina_store.hpp"

#include <chrono>
#include <stdexcept>

namespace ghost::user {

StoredStamina read_stamina(db::Transaction& transaction, std::int64_t user_id) {
  const db::Result result = transaction.execute(
      "SELECT current, updated_at FROM staminas WHERE user_id = $1", {user_id});
  if (result.rows.empty()) {
    throw std::runtime_error("ユーザーのスタミナの行が staminas にない");
  }
  const db::Row& row = result.rows.at(0);
  return {.current = row.at(0).get<std::int32_t>(),
          .updated_at = std::chrono::floor<std::chrono::milliseconds>(
              row.at(1).get<db::Timestamp>())};
}

void write_stamina(db::Transaction& transaction, std::int64_t user_id,
                   const StoredStamina& stamina) {
  const db::Result result = transaction.execute(
      "UPDATE staminas SET current = $2, updated_at = $3 WHERE user_id = $1",
      {user_id, stamina.current, stamina.updated_at});
  if (result.affected_rows != 1) {
    throw std::runtime_error("ユーザーのスタミナの行が staminas にない");
  }
}

}  // namespace ghost::user
