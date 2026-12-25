#include <algorithm>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/raid/raid.hpp"
#include "not_found.hpp"

namespace ghost::raid {
namespace {

struct AttackRequest {
  std::int64_t raid_id;
  std::int64_t damage;
};

std::variant<AttackRequest, http::Error> parse_attack(
    const server::Exchange& exchange) {
  const auto id = http::parse_id(exchange.parameters.at("raid_id"));
  if (!id) {
    return http::invalid_id("raid_id");
  }
  http::JsonBody body(exchange.request.body);
  const auto damage = body.required_integer("damage", kMinDamage, kMaxDamage);
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  return AttackRequest{.raid_id = *id, .damage = damage};
}

http::Response to_response(const AttackResult& result) {
  return http::json_response(200, {{"raid_id", result.raid_id},
                                   {"damage_dealt", result.damage_dealt},
                                   {"current_hp", result.current_hp},
                                   {"defeated", result.defeated}});
}

}  // namespace

// id、user_id、damage を取り違えると、単体テストと結合テストで残り HP か
// 攻撃の記録が合わなくなるので、型を分けない
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
std::variant<AttackResult, http::Error> attack(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    std::int64_t damage, const sim::Clock& clock,
    const std::function<void()>& wait_in_lock) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  // ロックを取る文では、その行だけを読む
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result locked = transaction.execute(
      "SELECT current_hp FROM raids WHERE id = $1 FOR UPDATE", {id});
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
  if (remaining == 0) {
    transaction.execute(
        "UPDATE raids SET current_hp = 0, status = 'defeated', "
        "defeated_at = $2, defeated_by_user_id = $3 WHERE id = $1",
        {id, now, user_id});
  } else {
    transaction.execute("UPDATE raids SET current_hp = $2 WHERE id = $1",
                        {id, remaining});
  }
  return AttackResult{.raid_id = id,
                      .damage_dealt = dealt,
                      .current_hp = remaining,
                      .defeated = remaining == 0};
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
                        request.damage, clock, [&exchange] {
                          // 1 つの行の取り合いを再現するため、
                          // トランザクションを開いたまま、
                          // ワーカーのスレッドで待つ
                          std::this_thread::sleep_for(exchange->take_delay());
                        });
        },
        to_response);
  };
}

}  // namespace ghost::raid
