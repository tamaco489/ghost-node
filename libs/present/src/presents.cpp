#include "ghost/present/presents.hpp"

#include <chrono>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "present_row.hpp"

namespace ghost::present {
namespace {

sim::Clock::TimePoint to_milliseconds(db::Timestamp time) {
  return std::chrono::floor<std::chrono::milliseconds>(time);
}

}  // namespace

nlohmann::json to_json(const Present& present) {
  return {
      {"reward", to_json(present.reward)},
      {"message", present.message},
      {"created_at", sim::to_utc_text(present.created_at)},
      {"expires_at", present.expires_at
                         ? nlohmann::json(sim::to_utc_text(*present.expires_at))
                         : nlohmann::json(nullptr)}};
}

Present to_present(const db::Row& row) {
  const auto type = parse_reward_type(row.at(1).get<std::string>());
  if (!type) {
    // 表の制約で入らない
    throw std::runtime_error("プレゼントの報酬の種類が分からない");
  }
  const auto expires_at = row.at(6).get_optional<db::Timestamp>();
  return {.id = row.at(0).get<std::int64_t>(),
          .reward = {.type = *type,
                     .item_id = row.at(2).get_optional<std::int64_t>(),
                     .quantity = row.at(3).get<std::int32_t>()},
          .message = row.at(4).get<std::string>(),
          .created_at = to_milliseconds(row.at(5).get<db::Timestamp>()),
          .expires_at = expires_at ? std::optional(to_milliseconds(*expires_at))
                                   : std::nullopt};
}

std::int64_t count_unexpired(db::Transaction& transaction, std::int64_t user_id,
                             sim::Clock::TimePoint now) {
  return transaction
      .execute(
          "SELECT count(*) FROM presents WHERE user_id = $1 "
          "AND received_at IS NULL "
          "AND (expires_at IS NULL OR expires_at > $2)",
          {user_id, now})
      .rows.at(0)
      .at(0)
      .get<std::int64_t>();
}

std::vector<Present> read_unreceived(db::Transaction& transaction,
                                     std::int64_t user_id) {
  const db::Result result = transaction.execute(
      "SELECT id, reward_type, item_id, quantity, message, created_at, "
      "expires_at FROM presents WHERE user_id = $1 AND received_at IS NULL "
      "ORDER BY created_at DESC, id DESC",
      {user_id});
  std::vector<Present> presents;
  presents.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    presents.push_back(to_present(row));
  }
  return presents;
}

void add_present(db::Transaction& transaction, std::int64_t user_id,
                 const NewPresent& present, sim::Clock::TimePoint now) {
  const auto expires_at =
      present.expires_at ? std::optional<db::Timestamp>(*present.expires_at)
                         : std::nullopt;
  transaction.execute(
      "INSERT INTO presents (user_id, reward_type, item_id, quantity, "
      "message, created_at, expires_at) "
      "VALUES ($1, $2, $3, $4::bigint::int, $5, $6, $7)",
      {user_id, std::string(to_text(present.reward.type)),
       present.reward.item_id, present.reward.quantity, present.message,
       present.created_at.value_or(now), expires_at});
}

void replace_presents(db::Transaction& transaction, std::int64_t user_id,
                      const std::vector<NewPresent>& presents,
                      sim::Clock::TimePoint now) {
  transaction.execute("DELETE FROM presents WHERE user_id = $1", {user_id});
  for (const NewPresent& present : presents) {
    add_present(transaction, user_id, present, now);
  }
}

}  // namespace ghost::present
