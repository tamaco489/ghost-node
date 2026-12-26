#include "ghost/quest/progress.hpp"

#include <chrono>
#include <nlohmann/json.hpp>

#include "progress_change.hpp"

namespace ghost::quest {

nlohmann::json to_json(const Progress& progress) {
  return {{"quest_id", progress.quest_id},
          {"started_at", sim::to_utc_text(progress.started_at)}};
}

std::optional<Progress> read_progress(db::Transaction& transaction,
                                      std::int64_t user_id) {
  const db::Result result = transaction.execute(
      "SELECT quest_id, started_at FROM quest_progress WHERE user_id = $1",
      {user_id});
  if (result.rows.empty()) {
    return std::nullopt;
  }
  const db::Row& row = result.rows.at(0);
  return Progress{.quest_id = row.at(0).get<std::int64_t>(),
                  .started_at = std::chrono::floor<std::chrono::milliseconds>(
                      row.at(1).get<db::Timestamp>())};
}

void add_progress(db::Transaction& transaction, std::int64_t user_id,
                  const Progress& progress) {
  transaction.execute(
      "INSERT INTO quest_progress (user_id, quest_id, started_at) "
      "VALUES ($1, $2, $3)",
      {user_id, progress.quest_id, progress.started_at});
}

bool remove_progress(db::Transaction& transaction, std::int64_t user_id,
                     std::int64_t quest_id) {
  const db::Result deleted = transaction.execute(
      "DELETE FROM quest_progress WHERE user_id = $1 AND quest_id = $2",
      {user_id, quest_id});
  return deleted.affected_rows == 1;
}

void replace_progress(db::Transaction& transaction, std::int64_t user_id,
                      const std::optional<Progress>& progress) {
  transaction.execute("DELETE FROM quest_progress WHERE user_id = $1",
                      {user_id});
  if (progress) {
    add_progress(transaction, user_id, *progress);
  }
}

}  // namespace ghost::quest
