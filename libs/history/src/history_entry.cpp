#include "ghost/history/history_entry.hpp"

namespace ghost::history {

void add_entry(db::Transaction& transaction, const Entry& entry) {
  transaction.execute(
      "INSERT INTO histories (user_id, type, summary, created_at) "
      "VALUES ($1, $2, $3, $4)",
      {entry.user_id, entry.type, entry.summary, entry.created_at});
}

}  // namespace ghost::history
