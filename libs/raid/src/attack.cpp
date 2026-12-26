#include <algorithm>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/raid/raid.hpp"
#include "ghost/server/respond.hpp"
#include "not_found.hpp"

namespace ghost::raid {
namespace {

struct AttackRequest {
  std::int64_t raid_id;
  std::int64_t damage;
};

std::variant<AttackRequest, http::Error> parse_attack(
    const server::Exchange& exchange) {
  auto id = server::parse_path_id(exchange, "raid_id");
  if (auto* error = std::get_if<http::Error>(&id)) {
    return std::move(*error);
  }
  http::JsonBody body(exchange.request.body);
  const auto damage = body.required_integer("damage", kMinDamage, kMaxDamage);
  if (auto error = body.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  return AttackRequest{.raid_id = std::get<std::int64_t>(id), .damage = damage};
}

http::Response to_response(const AttackResult& result) {
  return http::json_response(200, {{"raid_id", result.raid_id},
                                   {"damage_dealt", result.damage_dealt},
                                   {"current_hp", result.current_hp},
                                   {"defeated", result.defeated}});
}

// 攻撃のあとの残り HP を書く。残り HP が 0 なら、討伐も記録する
void save_hp(db::Transaction& transaction, const AttackResult& result,
             std::int64_t user_id, sim::Clock::TimePoint now) {
  if (result.defeated) {
    transaction.execute(
        "UPDATE raids SET current_hp = 0, status = 'defeated', "
        "defeated_at = $2, defeated_by_user_id = $3 WHERE id = $1",
        {result.raid_id, now, user_id});
    return;
  }
  transaction.execute("UPDATE raids SET current_hp = $2 WHERE id = $1",
                      {result.raid_id, result.current_hp});
}

}  // namespace

// id、user_id、damage を取り違えると、
// 単体テストと結合テストで残り HP か攻撃の記録が合わなくなる。
// そのため、型を分けない
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
std::variant<AttackResult, http::Error> attack(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    std::int64_t damage, const sim::Clock& clock,
    const std::function<void()>& wait_in_lock) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  // ロックを取る文では、その行だけを読む
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result locked = transaction.execute(
      "SELECT current_hp FROM raids WHERE id = $1 /* FOR UPDATE */", {id});
  if (locked.rows.empty()) {
    return not_found(id);
  }
  wait_in_lock();
  const auto now = clock.now();

  const std::int64_t hp = locked.rows.at(0).at(0).get<std::int64_t>();
  if (hp == 0) {
    return http::Error{
        .status = 409,
        .code = "raid_defeated",
        .message = "raid " + std::to_string(id) + " has already been defeated"};
  }
  const std::int64_t dealt = std::min(damage, hp);
  const std::int64_t remaining = hp - dealt;
  transaction.execute(
      "INSERT INTO raid_attacks (raid_id, user_id, damage_dealt, attacked_at) "
      "VALUES ($1, $2, $3, $4)",
      {id, user_id, dealt, now});
  const AttackResult result{.raid_id = id,
                            .damage_dealt = dealt,
                            .current_hp = remaining,
                            .defeated = remaining == 0};
  save_hp(transaction, result, user_id, now);
  return result;
}

server::Handler attack_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kContention, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_attack(*exchange);
        },
        [exchange, &clock](db::Transaction& transaction,
                           const auth::Authenticated& caller,
                           const AttackRequest& request) {
          return attack(transaction, request.raid_id, caller.user_id,
                        request.damage, clock,
                        server::wait_in_row_lock(exchange));
        },
        to_response);
  };
}

}  // namespace ghost::raid
