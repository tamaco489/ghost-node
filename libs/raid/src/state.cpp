#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/raid/raid.hpp"
#include "not_found.hpp"

namespace ghost::raid {
namespace {

constexpr const char* kActive = "active";
constexpr const char* kDefeated = "defeated";

std::optional<sim::Clock::TimePoint> to_time_point(const db::Value& value) {
  const auto time = value.get_optional<db::Timestamp>();
  if (!time) {
    return std::nullopt;
  }
  return std::chrono::floor<std::chrono::milliseconds>(*time);
}

Raid to_raid(std::int64_t id, const db::Row& row) {
  return Raid{.id = id,
              .name = row.at(0).get<std::string>(),
              .max_hp = row.at(1).get<std::int64_t>(),
              .current_hp = row.at(2).get<std::int64_t>(),
              .status = row.at(3).get<std::string>(),
              .defeated_at = to_time_point(row.at(4)),
              .defeated_by_user_id = row.at(5).get_optional<std::int64_t>()};
}

std::variant<Raid, http::Error> read_raid(db::Transaction& transaction,
                                          std::int64_t id) {
  const db::Result result = transaction.execute(
      "SELECT name, max_hp, current_hp, status, defeated_at, "
      "defeated_by_user_id FROM raids WHERE id = $1",
      {id});
  if (result.rows.empty()) {
    return not_found(id);
  }
  return to_raid(id, result.rows.at(0));
}

}  // namespace

nlohmann::json to_json(const Raid& raid) {
  nlohmann::json defeated_at = nullptr;
  if (raid.defeated_at) {
    defeated_at = sim::to_utc_text(*raid.defeated_at);
  }
  nlohmann::json defeated_by = nullptr;
  if (raid.defeated_by_user_id) {
    defeated_by = *raid.defeated_by_user_id;
  }
  return {{"id", raid.id},
          {"name", raid.name},
          {"max_hp", raid.max_hp},
          {"current_hp", raid.current_hp},
          {"status", raid.status},
          {"defeated_at", std::move(defeated_at)},
          {"defeated_by_user_id", std::move(defeated_by)}};
}

std::variant<Raid, http::Error> change_hp(db::Transaction& transaction,
                                          std::int64_t id,
                                          const HpChange& change,
                                          sim::Clock::TimePoint now) {
  // ロックを取る文では、その行だけを読む
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result locked = transaction.execute(
      "SELECT id FROM raids WHERE id = $1 FOR UPDATE", {id});
  if (locked.rows.empty()) {
    return not_found(id);
  }
  // ロックのあとの別の文で消す。1 つの文にまとめると、ロックを待っている間に
  // 確定した攻撃の記録が残る
  transaction.execute("DELETE FROM raid_attacks WHERE raid_id = $1", {id});
  const bool defeated = change.current_hp == 0;
  const std::optional<db::Timestamp> defeated_at =
      defeated ? std::optional<db::Timestamp>(now) : std::nullopt;
  transaction.execute(
      "UPDATE raids SET max_hp = $2, current_hp = $3, status = $4, "
      "defeated_at = $5, defeated_by_user_id = NULL WHERE id = $1",
      {id, change.max_hp, change.current_hp,
       std::string(defeated ? kDefeated : kActive), defeated_at});
  return read_raid(transaction, id);
}

void restore_raids(db::Transaction& transaction) {
  // UPDATE だけでは、行をロックする順番を決められない。番号の順にそろえ、
  // ほかの処理とのデッドロックを防ぐ
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  transaction.execute("SELECT id FROM raids ORDER BY id FOR UPDATE", {});
  // すべてのレイドの行をロックしたので、処理中の攻撃はもうない
  transaction.execute("DELETE FROM raid_attacks", {});
  transaction.execute(
      "UPDATE raids SET max_hp = initial_max_hp, current_hp = initial_max_hp, "
      "status = 'active', defeated_at = NULL, defeated_by_user_id = NULL",
      {});
}

server::Handler status_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/)
            -> std::variant<std::int64_t, http::Error> {
          const auto id = http::parse_id(exchange->parameters.at("raid_id"));
          if (!id) {
            return http::invalid_id("raid_id");
          }
          return *id;
        },
        [](db::Transaction& transaction, const auth::Authenticated& /*caller*/,
           std::int64_t id) { return read_raid(transaction, id); },
        [exchange](Raid raid) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [raid = std::move(raid)] {
                                return http::json_response(200, to_json(raid));
                              }};
        });
  };
}

}  // namespace ghost::raid
