#include "ghost/guild/guild.hpp"

#include <chrono>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::guild {
namespace {

http::Error not_found(std::int64_t id) {
  return {.status = 404,
          .code = "guild_not_found",
          .message = "guild " + std::to_string(id) + " was not found"};
}

http::Error conflict(std::string code, std::int64_t id,
                     const std::string& reason) {
  return {.status = 409,
          .code = std::move(code),
          .message = "guild " + std::to_string(id) + ": " + reason};
}

http::Error already_in_guild(std::int64_t id) {
  return conflict("already_in_guild", id, "the user is already in a guild");
}

sim::Clock::TimePoint to_time_point(const db::Value& value) {
  return std::chrono::floor<std::chrono::milliseconds>(
      value.get<db::Timestamp>());
}

std::variant<std::int64_t, http::Error> parse_guild_id(
    const server::Exchange& exchange) {
  const auto id = http::parse_id(exchange.parameters.at("guild_id"));
  if (!id) {
    return http::invalid_id("guild_id");
  }
  return *id;
}

http::Response to_response(const Guild& guild) {
  nlohmann::json members = nlohmann::json::array();
  for (const Member& member : guild.members) {
    members.push_back({{"user_id", member.user_id},
                       {"name", member.name},
                       {"joined_at", sim::to_utc_text(member.joined_at)}});
  }
  return http::json_response(200, {{"id", guild.id},
                                   {"name", guild.name},
                                   {"capacity", guild.capacity},
                                   {"member_count", guild.member_count},
                                   {"members", std::move(members)},
                                   {"shared_coins", guild.shared_coins}});
}

http::Response to_response(const Membership& membership) {
  return http::json_response(
      200, {{"guild_id", membership.guild_id},
            {"member_count", membership.member_count},
            {"capacity", membership.capacity},
            {"joined_at", sim::to_utc_text(membership.joined_at)}});
}

http::Response to_response(const Donation& donation) {
  return http::json_response(200, {{"guild_id", donation.guild_id},
                                   {"donated_coins", donation.donated_coins},
                                   {"shared_coins", donation.shared_coins},
                                   {"coins", donation.coins}});
}

// 検査した寄付のリクエスト。
struct DonationRequest {
  std::int64_t guild_id;
  std::int64_t coins;
};

}  // namespace

std::variant<Guild, http::Error> read_guild(db::Transaction& transaction,
                                            std::int64_t id) {
  // READ COMMITTED では、文ごとに見える時点が変わる。
  // ギルドの行とメンバーを別の文で読むと、
  // 間に加入が確定したとき、member_count とメンバーの数がずれる。
  // 1 つの文なら 1 つの時点で読め、行もロックしない。
  // LATERAL で先にメンバーを 100 人に絞ってから、名前を結ぶ
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html#XACT-READ-COMMITTED
  const db::Result result = transaction.execute(
      "SELECT g.name, g.capacity, g.member_count, g.shared_coins, "
      "m.user_id, u.name, m.joined_at FROM guilds AS g "
      "LEFT JOIN LATERAL (SELECT user_id, joined_at FROM guild_members "
      "WHERE guild_id = g.id ORDER BY joined_at, user_id LIMIT 100) AS m "
      "ON true LEFT JOIN users AS u ON u.id = m.user_id "
      "WHERE g.id = $1 ORDER BY m.joined_at, m.user_id",
      {id});
  if (result.rows.empty()) {
    return not_found(id);
  }
  const db::Row& first = result.rows.at(0);
  Guild guild{.id = id,
              .name = first.at(0).get<std::string>(),
              .capacity = first.at(1).get<std::int32_t>(),
              .member_count = first.at(2).get<std::int32_t>(),
              .shared_coins = first.at(3).get<std::int64_t>(),
              .members = {}};
  for (const db::Row& row : result.rows) {
    // メンバーがいないギルドは、メンバーの列が NULL の 1 行になる
    if (row.at(4).is_null()) {
      continue;
    }
    guild.members.push_back({.user_id = row.at(4).get<std::int64_t>(),
                             .name = row.at(5).get<std::string>(),
                             .joined_at = to_time_point(row.at(6))});
  }
  return guild;
}

std::variant<Membership, http::Error> join(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    const sim::Clock& clock, const std::function<void()>& wait_in_lock) {
  // ロックを取る文では、その行だけを読む。
  // ほかの表を一緒に読むと、待ったあとに、その表だけ古い値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result guilds = transaction.execute(
      "SELECT capacity, member_count FROM guilds WHERE id = $1 FOR UPDATE",
      {id});
  if (guilds.rows.empty()) {
    return not_found(id);
  }
  wait_in_lock();
  const auto now = clock.now();

  const db::Row& row = guilds.rows.at(0);
  const auto capacity = row.at(0).get<std::int32_t>();
  const auto member_count = row.at(1).get<std::int32_t>();
  const db::Result joined = transaction.execute(
      "SELECT guild_id FROM guild_members WHERE user_id = $1", {user_id});
  if (!joined.rows.empty()) {
    return already_in_guild(id);
  }
  if (member_count >= capacity) {
    return conflict("guild_full", id, "the guild is full");
  }

  // 別のギルドへの同時の加入は、ユーザーの行をロックせず、主キーで防ぐ。
  // 違反は例外にせず、0 行で受ける
  const db::Result inserted = transaction.execute(
      "INSERT INTO guild_members (user_id, guild_id, joined_at) "
      "VALUES ($1, $2, $3) ON CONFLICT (user_id) DO NOTHING RETURNING user_id",
      {user_id, id, now});
  if (inserted.rows.empty()) {
    return already_in_guild(id);
  }
  transaction.execute(
      "UPDATE guilds SET member_count = member_count + 1 WHERE id = $1", {id});
  return Membership{.guild_id = id,
                    .member_count = member_count + 1,
                    .capacity = capacity,
                    .joined_at = now};
}

std::variant<Donation, http::Error> donate(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    std::int64_t coins, const std::function<void()>& wait_in_lock) {
  // ロックの順番は、ギルドの行、ユーザーの行。
  // ロックを取る文では、その行だけを読む
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  const db::Result guilds = transaction.execute(
      "SELECT shared_coins FROM guilds WHERE id = $1 FOR UPDATE", {id});
  if (guilds.rows.empty()) {
    return not_found(id);
  }
  wait_in_lock();

  const db::Result members = transaction.execute(
      "SELECT guild_id FROM guild_members WHERE user_id = $1 AND guild_id = $2",
      {user_id, id});
  if (members.rows.empty()) {
    return conflict("not_a_member", id, "the user is not a member");
  }

  if (!auth::lock_user(transaction, user_id)) {
    throw std::runtime_error("user " + std::to_string(user_id) +
                             " disappeared while donating");
  }
  const db::Result wallets = transaction.execute(
      "SELECT coins FROM wallets WHERE user_id = $1", {user_id});
  if (wallets.rows.empty()) {
    throw std::runtime_error("user " + std::to_string(user_id) +
                             " has no wallet");
  }
  const auto owned = wallets.rows.at(0).at(0).get<std::int64_t>();
  if (owned < coins) {
    return http::Error{.status = 422,
                       .code = "insufficient_coins",
                       .message = "the user does not have enough coins"};
  }

  transaction.execute(
      "UPDATE wallets SET coins = coins - $1 WHERE user_id = $2",
      {coins, user_id});
  transaction.execute(
      "UPDATE guilds SET shared_coins = shared_coins + $1 WHERE id = $2",
      {coins, id});
  return Donation{
      .guild_id = id,
      .donated_coins = coins,
      .shared_coins = guilds.rows.at(0).at(0).get<std::int64_t>() + coins,
      .coins = owned - coins};
}

void restore_guilds(db::Transaction& transaction) {
  // UPDATE だけでは、行をロックする順番を決められない。
  // 番号の順にそろえ、ほかの処理とのデッドロックを防ぐ
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  transaction.execute("SELECT id FROM guilds ORDER BY id FOR UPDATE", {});
  // すべてのギルドの行をロックしたので、処理中の加入はもうない
  transaction.execute("DELETE FROM guild_members", {});
  transaction.execute(
      "UPDATE guilds SET member_count = 0, shared_coins = initial_shared_coins",
      {});
}

server::Handler guild_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_guild_id(*exchange);
        },
        [](db::Transaction& transaction, const auth::Authenticated& /*caller*/,
           std::int64_t id) { return read_guild(transaction, id); },
        [exchange](Guild guild) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [guild = std::move(guild)] {
                                return to_response(guild);
                              }};
        });
  };
}

server::Handler join_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kContention, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_guild_id(*exchange);
        },
        [exchange, &clock](db::Transaction& transaction,
                           const auth::Authenticated& caller, std::int64_t id) {
          return join(transaction, id, caller.user_id, clock, [&exchange] {
            // 1 つの行の取り合いを再現するため、トランザクションを開いたまま、
            // ワーカーのスレッドで待つ
            std::this_thread::sleep_for(exchange->take_delay());
          });
        },
        [](const Membership& membership) { return to_response(membership); });
  };
}

server::Handler donate_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kContention, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/)
            -> std::variant<DonationRequest, http::Error> {
          const auto id = parse_guild_id(*exchange);
          if (const auto* error = std::get_if<http::Error>(&id)) {
            return *error;
          }
          http::JsonBody body(exchange->request.body);
          const auto coins =
              body.required_integer("coins", 1, kMaxDonationCoins);
          if (const auto error = body.finish(http::UnknownFields::kIgnore)) {
            return *error;
          }
          return DonationRequest{.guild_id = std::get<std::int64_t>(id),
                                 .coins = coins};
        },
        [exchange](db::Transaction& transaction,
                   const auth::Authenticated& caller,
                   const DonationRequest& request) {
          return donate(transaction, request.guild_id, caller.user_id,
                        request.coins, [&exchange] {
                          // 1 つの行の取り合いを再現するため、
                          // トランザクションを開いたまま、
                          // ワーカーのスレッドで待つ
                          std::this_thread::sleep_for(exchange->take_delay());
                        });
        },
        [](const Donation& donation) { return to_response(donation); });
  };
}

}  // namespace ghost::guild
