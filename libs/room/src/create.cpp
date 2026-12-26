#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/room/room.hpp"
#include "ghost/server/respond.hpp"
#include "ghost/sim/injection.hpp"
#include "room_common.hpp"

namespace ghost::room {
namespace {

// 作成の本文の capacity の範囲と既定値。
constexpr std::int32_t kMinCapacity = 2;
constexpr std::int32_t kMaxCapacity = 8;
constexpr std::int32_t kDefaultCapacity = 4;

// 割り当てるゲームサーバーの数。server_address の番号は 1 からこの数まで。
constexpr std::int64_t kGameServers = 16;

// 割り当てるゲームサーバーの番号を引く乱数の列
constexpr std::string_view kServerStream = "room_allocator:server";

http::Error room_server_unavailable() {
  return {.status = 503,
          .code = "room_server_unavailable",
          .message = "no room server could be allocated"};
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

// 作成の検査を通ったリクエスト。
struct Creation {
  std::int64_t owner_user_id;
  std::int32_t capacity;
};

// ルームを足した結果。409 も遅延を待ってから返すので、待たずに返す 500 と
// 分けて、値として渡す
struct DelayedResult {
  std::variant<Room, http::Error> result;
};

// 割り当てと DB の障害の遅延を待ったあと、ルームを足して確定する。
server::Step insert_room(const server::ExchangePtr& exchange,
                         const sim::Clock& clock, const Creation& creation,
                         const std::string& address,
                         const sim::CallDecision& fault) {
  return server::on_worker(
      server::WorkerGroup::kGeneral,
      [&clock, creation, address, fault](db::Connection& connection)
          -> std::variant<DelayedResult, http::Error> {
        const auto transaction = connection.begin();
        if (fault.result != sim::CallResult::kSuccess) {
          return http::internal_error();
        }
        auto result = create_room(*transaction, creation.owner_user_id,
                                  creation.capacity, address, clock);
        if (std::holds_alternative<Room>(result)) {
          transaction->commit();
        }
        return DelayedResult{std::move(result)};
      },
      [exchange](const std::variant<DelayedResult, http::Error>& delayed)
          -> server::Step {
        if (const auto* error = std::get_if<http::Error>(&delayed)) {
          return http::error_response(*error);
        }
        const auto& result = std::get<DelayedResult>(delayed).result;
        if (const auto* error = std::get_if<http::Error>(&result)) {
          return server::respond_after_delay(exchange,
                                             http::error_response(*error));
        }
        return server::respond_after_delay(
            exchange, to_response(201, std::get<Room>(result)));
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
          return server::respond_after_delay(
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

}  // namespace ghost::room
