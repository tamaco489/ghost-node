#include "ghost/friend/friend_request.hpp"

#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::friends {
namespace {

// 409 と 422 も遅延を待ってから返すので、work の失敗ではなく、値として渡す
struct DelayedResult {
  std::variant<FriendRequest, http::Error> result;
};

http::Error target_error(int status, std::string code,
                         std::int64_t target_user_id,
                         const std::string& reason) {
  return {.status = status,
          .code = std::move(code),
          .message = "user " + std::to_string(target_user_id) + " " + reason};
}

// 本文の target_user_id を読む。user_id は、申請する側のユーザー。
std::variant<std::int64_t, http::Error> parse_target(const std::string& text,
                                                     std::int64_t user_id) {
  http::JsonBody body(text);
  const auto target_user_id = body.required_integer(
      "target_user_id", 1, std::numeric_limits<std::int64_t>::max());
  if (auto error = body.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  if (target_user_id == user_id) {
    return http::invalid_parameter("target_user_id must be another user");
  }
  return target_user_id;
}

http::Response to_response(const DelayedResult& delayed) {
  if (const auto* error = std::get_if<http::Error>(&delayed.result)) {
    return http::error_response(*error);
  }
  const auto& request = std::get<FriendRequest>(delayed.result);
  return http::json_response(
      201, {{"request_id", request.id},
            {"target_user_id", request.target_user_id},
            {"status", "pending"},
            {"created_at", sim::to_utc_text(request.created_at)}});
}

}  // namespace

std::variant<FriendRequest, http::Error> request_friend(
    db::Transaction& transaction, std::int64_t user_id,
    std::int64_t target_user_id, const sim::Clock& clock) {
  // ロックを取る文では、その行だけを読む。
  // フレンドと申請の表を一緒に読むと、待ったあとに、その表だけ古い値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  if (!auth::lock_user(transaction, target_user_id)) {
    return target_error(404, "user_not_found", target_user_id, "was not found");
  }
  // 1 つの関係を両方の向きの 2 行で持つので、片方の向きだけを読む
  const db::Result friendship = transaction.execute(
      "SELECT 1 FROM friendships WHERE user_id = $1 AND friend_user_id = $2",
      {target_user_id, user_id});
  if (!friendship.rows.empty()) {
    return target_error(409, "already_friends", target_user_id,
                        "is already a friend");
  }
  const db::Result requested = transaction.execute(
      "SELECT 1 FROM friend_requests "
      "WHERE from_user_id = $1 AND target_user_id = $2",
      {user_id, target_user_id});
  if (!requested.rows.empty()) {
    return target_error(409, "already_requested", target_user_id,
                        "already has a request from the user");
  }
  const db::Result total = transaction.execute(
      "SELECT (SELECT count(*) FROM friendships WHERE user_id = $1) + "
      "(SELECT count(*) FROM friend_requests WHERE target_user_id = $1)",
      {target_user_id});
  if (total.rows.at(0).at(0).get<std::int64_t>() >= kFriendLimit) {
    return target_error(422, "friend_limit_reached", target_user_id,
                        "has reached the friend limit");
  }

  const auto now = clock.now();
  const db::Result inserted = transaction.execute(
      "INSERT INTO friend_requests "
      "(from_user_id, target_user_id, status, created_at) "
      "VALUES ($1, $2, 'pending', $3) RETURNING id",
      {user_id, target_user_id, now});
  return FriendRequest{.id = inserted.rows.at(0).at(0).get<std::int64_t>(),
                       .target_user_id = target_user_id,
                       .created_at = now};
}

void clear_friend_requests(db::Transaction& transaction) {
  // TRUNCATE は表全体をロックし、処理中の申請を待つので使わない
  transaction.execute("DELETE FROM friend_requests", {});
}

server::Handler friend_request_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& caller) {
          return parse_target(exchange->request.body, caller.user_id);
        },
        [&clock](
            db::Transaction& transaction, const auth::Authenticated& caller,
            std::int64_t target) -> std::variant<DelayedResult, http::Error> {
          auto result =
              request_friend(transaction, caller.user_id, target, clock);
          // 相手がいない 404 では待たない
          if (auto* error = std::get_if<http::Error>(&result);
              error != nullptr && error->status == 404) {
            return std::move(*error);
          }
          return DelayedResult{std::move(result)};
        },
        [exchange](DelayedResult delayed) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [delayed = std::move(delayed)] {
                                return to_response(delayed);
                              }};
        });
  };
}

}  // namespace ghost::friends
