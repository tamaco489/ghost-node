#include "ghost/room/room.hpp"

#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::room {
namespace {

// 割り当てるゲームサーバーの番号を引く乱数の列
constexpr std::string_view kServerStream = "room_allocator:server";

http::Error not_found(std::int64_t id) {
  return {.status = 404,
          .code = "room_not_found",
          .message = "room " + std::to_string(id) + " was not found"};
}

http::Error already_in_room() {
  return {.status = 409,
          .code = "already_in_room",
          .message = "the user is already in a room"};
}

http::Error room_full(std::int64_t id) {
  return {.status = 409,
          .code = "room_full",
          .message = "room " + std::to_string(id) + " is full"};
}

http::Error room_server_unavailable() {
  return {.status = 503,
          .code = "room_server_unavailable",
          .message = "no room server could be allocated"};
}

sim::Clock::TimePoint to_time_point(const db::Value& value) {
  return std::chrono::floor<std::chrono::milliseconds>(
      value.get<db::Timestamp>());
}

std::variant<std::int64_t, http::Error> parse_room_id(
    const server::Exchange& exchange) {
  const auto id = http::parse_id(exchange.parameters.at("room_id"));
  if (!id) {
    return http::invalid_id("room_id");
  }
  return *id;
}

std::variant<std::int32_t, http::Error> parse_capacity(
    const std::string& text) {
  // 空の本文は {} と同じに扱う
  http::JsonBody body(text.empty() ? "{}" : text);
  const auto capacity =
      body.optional_integer("capacity", kMinCapacity, kMaxCapacity);
  if (auto error = body.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  // 範囲を確かめたので、int32 に収まる
  return static_cast<std::int32_t>(capacity.value_or(kDefaultCapacity));
}

http::Response to_response(int status, const Room& room) {
  nlohmann::json members = nlohmann::json::array();
  for (const Member& member : room.members) {
    members.push_back({{"user_id", member.user_id},
                       {"name", member.name},
                       {"joined_at", sim::to_utc_text(member.joined_at)}});
  }
  return http::json_response(
      status, {{"id", room.id},
               {"owner_user_id", room.owner_user_id},
               {"capacity", room.capacity},
               {"members", std::move(members)},
               {"server_address", room.server_address},
               {"created_at", sim::to_utc_text(room.created_at)}});
}

// 注入したエンドポイントの遅延を、ループのタイマーで待ってから応答する。
server::Step respond_after_delay(const server::ExchangePtr& exchange,
                                 http::Response response) {
  return server::Wait{
      .delay = exchange->take_delay(),
      .next = [response = std::move(response)] { return response; }};
}

// 作成の検査を通ったリクエスト。
struct Creation {
  std::int64_t owner_user_id;
  std::int32_t capacity;
};

// ルームを足した結果。409 も遅延を待ってから返すので、待たずに返す 500 と
// 分けて、値として渡す
struct Outcome {
  std::variant<Room, http::Error> result;
};

// 割り当てと DB の障害の遅延を待ったあと、ルームを足して確定する。
server::Step insert_room(const server::ExchangePtr& exchange,
                         const sim::Clock& clock, const Creation& creation,
                         const std::string& address,
                         const sim::CallDecision& fault) {
  return server::on_worker(
      server::WorkerGroup::kGeneral,
      [&clock, creation, address, fault](
          db::Connection& connection) -> std::variant<Outcome, http::Error> {
        const auto transaction = connection.begin();
        if (fault.result != sim::CallResult::kSuccess) {
          return http::internal_error();
        }
        auto result = create_room(*transaction, creation.owner_user_id,
                                  creation.capacity, address, clock);
        if (std::holds_alternative<Room>(result)) {
          transaction->commit();
        }
        return Outcome{std::move(result)};
      },
      [exchange](
          const std::variant<Outcome, http::Error>& outcome) -> server::Step {
        if (const auto* error = std::get_if<http::Error>(&outcome)) {
          return http::error_response(*error);
        }
        const auto& result = std::get<Outcome>(outcome).result;
        if (const auto* error = std::get_if<http::Error>(&result)) {
          return respond_after_delay(exchange, http::error_response(*error));
        }
        return respond_after_delay(exchange,
                                   to_response(201, std::get<Room>(result)));
      });
}

// ルームの割り当てを呼び、その遅延をループのタイマーで待つ。トランザクションは
// 開かず、ワーカーも接続も持たない。成功したら、DB の障害を引いて待ってから、
// ルームを足す。
server::Step allocate(const server::ExchangePtr& exchange,
                      const sim::Clock& clock, sim::Random& random,
                      const Creation& creation) {
  const sim::CallDecision allocation = exchange->take_call(kAllocatorTarget);
  // 割り当ての結果によらず引き、失敗の率を変えても、番号の列がずれないように
  // する
  std::string address =
      server_address(random.uniform(kServerStream, 1, kGameServers));
  return server::Wait{
      .delay = allocation.delay,
      .next = [exchange, &clock, creation, allocation,
               address = std::move(address)]() -> server::Step {
        if (allocation.result != sim::CallResult::kSuccess) {
          return respond_after_delay(
              exchange, http::error_response(room_server_unavailable()));
        }
        const sim::CallDecision fault = exchange->take_database_fault();
        return server::Wait{
            .delay = fault.delay,
            .next = [exchange, &clock, creation, address, fault] {
              return insert_room(exchange, clock, creation, address, fault);
            }};
      }};
}

}  // namespace

std::variant<Room, http::Error> read_room(db::Transaction& transaction,
                                          std::int64_t id) {
  const db::Result rooms = transaction.execute(
      "SELECT owner_user_id, capacity, server_address, created_at FROM rooms "
      "WHERE id = $1",
      {id});
  if (rooms.rows.empty()) {
    return not_found(id);
  }
  const db::Row& row = rooms.rows.at(0);
  Room room{.id = id,
            .owner_user_id = row.at(0).get<std::int64_t>(),
            .capacity = row.at(1).get<std::int32_t>(),
            .members = {},
            .server_address = row.at(2).get<std::string>(),
            .created_at = to_time_point(row.at(3))};
  const db::Result members = transaction.execute(
      "SELECT m.user_id, u.name, m.joined_at FROM room_members AS m "
      "JOIN users AS u ON u.id = m.user_id WHERE m.room_id = $1 "
      "ORDER BY m.joined_at, m.user_id",
      {id});
  for (const db::Row& member : members.rows) {
    room.members.push_back({.user_id = member.at(0).get<std::int64_t>(),
                            .name = member.at(1).get<std::string>(),
                            .joined_at = to_time_point(member.at(2))});
  }
  return room;
}

bool is_in_room(db::Transaction& transaction, std::int64_t user_id) {
  return !transaction
              .execute("SELECT room_id FROM room_members WHERE user_id = $1",
                       {user_id})
              .rows.empty();
}

std::variant<Room, http::Error> create_room(db::Transaction& transaction,
                                            std::int64_t owner_user_id,
                                            std::int32_t capacity,
                                            const std::string& server_address,
                                            const sim::Clock& clock) {
  const auto now = clock.now();
  const db::Result rooms = transaction.execute(
      "INSERT INTO rooms (owner_user_id, capacity, member_count, "
      "server_address, created_at) VALUES ($1, $2, 1, $3, $4) RETURNING id",
      {owner_user_id, capacity, server_address, now});
  const auto id = rooms.rows.at(0).at(0).get<std::int64_t>();
  // 割り当てを待つ間に、ほかのルームに入っていることがある。ユーザーの行を
  // ロックせず、主キーで防ぐ。違反は例外にせず、0 行で受ける
  const db::Result inserted = transaction.execute(
      "INSERT INTO room_members (user_id, room_id, joined_at) "
      "VALUES ($1, $2, $3) ON CONFLICT (user_id) DO NOTHING RETURNING user_id",
      {owner_user_id, id, now});
  if (inserted.rows.empty()) {
    return already_in_room();
  }
  return read_room(transaction, id);
}

std::variant<Room, http::Error> join(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    const sim::Clock& clock, const std::function<void()>& wait_in_lock) {
  // ロックを取る文では、その行だけを読む。ほかの表を一緒に読むと、待ったあとに、
  // その表だけ古い値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result rooms = transaction.execute(
      "SELECT capacity, member_count FROM rooms WHERE id = $1 FOR UPDATE",
      {id});
  if (rooms.rows.empty()) {
    return not_found(id);
  }
  wait_in_lock();
  const auto now = clock.now();

  const db::Row& row = rooms.rows.at(0);
  const auto capacity = row.at(0).get<std::int32_t>();
  const auto member_count = row.at(1).get<std::int32_t>();
  if (is_in_room(transaction, user_id)) {
    return already_in_room();
  }
  if (member_count >= capacity) {
    return room_full(id);
  }

  // 別のルームへの同時の参加と作成は、ユーザーの行をロックせず、主キーで防ぐ。
  // 違反は例外にせず、0 行で受ける
  const db::Result inserted = transaction.execute(
      "INSERT INTO room_members (user_id, room_id, joined_at) "
      "VALUES ($1, $2, $3) ON CONFLICT (user_id) DO NOTHING RETURNING user_id",
      {user_id, id, now});
  if (inserted.rows.empty()) {
    return already_in_room();
  }
  transaction.execute(
      "UPDATE rooms SET member_count = member_count + 1 WHERE id = $1", {id});
  return read_room(transaction, id);
}

void restore_rooms(db::Transaction& transaction) {
  // 確定前の作成の行はまだ見えないので消さない。初期化のあとに確定した作成は
  // 残る
  // DELETE だけでは、行をロックする順番を決められない。番号の順にそろえ、
  // 参加の処理とのデッドロックを防ぐ
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  transaction.execute("SELECT id FROM rooms ORDER BY id FOR UPDATE", {});
  // すべてのルームの行をロックしたので、処理中の参加はもうない
  transaction.execute("DELETE FROM room_members", {});
  transaction.execute("DELETE FROM rooms", {});
}

std::string server_address(std::int64_t number) {
  std::string digits = std::to_string(number);
  if (digits.size() < 2) {
    digits.insert(0, 1, '0');
  }
  return "game-" + digits + ".example.internal:7777";
}

server::Handler create_handler(const sim::Clock& clock, sim::Random& random) {
  return
      [&clock, &random](const server::ExchangePtr& exchange) -> server::Step {
        return auth::on_authenticated_precheck(
            server::WorkerGroup::kGeneral, exchange, clock,
            [exchange](const auth::Authenticated& /*caller*/) {
              return parse_capacity(exchange->request.body);
            },
            [](db::Transaction& transaction, const auth::Authenticated& caller,
               std::int32_t capacity) -> std::variant<Creation, http::Error> {
              // 割り当ての前に分かるときは、割り当てを呼ばず、待たない
              if (is_in_room(transaction, caller.user_id)) {
                return already_in_room();
              }
              return Creation{.owner_user_id = caller.user_id,
                              .capacity = capacity};
            },
            [exchange, &clock, &random](const Creation& creation) {
              return allocate(exchange, clock, random, creation);
            });
      };
}

server::Handler room_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_room_id(*exchange);
        },
        [](db::Transaction& transaction, const auth::Authenticated& /*caller*/,
           std::int64_t id) { return read_room(transaction, id); },
        [exchange](const Room& room) {
          return respond_after_delay(exchange, to_response(200, room));
        });
  };
}

server::Handler join_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kContention, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_room_id(*exchange);
        },
        [exchange, &clock](db::Transaction& transaction,
                           const auth::Authenticated& caller, std::int64_t id) {
          return join(transaction, id, caller.user_id, clock, [&exchange] {
            // 1 つの行の取り合いを再現するため、トランザクションを開いたまま、
            // ワーカーのスレッドで待つ
            std::this_thread::sleep_for(exchange->take_delay());
          });
        },
        [](const Room& room) { return to_response(200, room); });
  };
}

}  // namespace ghost::room
