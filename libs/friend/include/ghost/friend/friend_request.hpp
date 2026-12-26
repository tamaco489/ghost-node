#pragma once

#include <cstdint>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

// friend は予約語で名前空間に使えないので、モジュールの名前と違う名前にする
namespace ghost::friends {

// 1 人のフレンドの上限。受け取った申請も数に入れる。
inline constexpr std::int64_t kFriendLimit = 50;

// 確定する前の申請。
struct FriendRequest {
  std::int64_t id;
  std::int64_t target_user_id;
  sim::Clock::TimePoint created_at;
};

// user_id のユーザーから target_user_id のユーザーに、フレンド申請を送る。
// 2 つには違う値を渡す。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 相手のユーザーの行だけをロックし、トランザクションが終わるまで持つ。
// 同じ相手への申請は 1 件ずつ進み、互いへの申請はデッドロックしない。
// clock は、すべてを確かめたあとに 1 回だけ読む。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - 相手がいない: 404 の user_not_found
// - すでにフレンド: 409 の already_friends
// - すでに申請した: 409 の already_requested
// - 相手のフレンドと、相手が受け取った申請の合計が kFriendLimit 以上:
//   422 の friend_limit_reached
[[nodiscard]] std::variant<FriendRequest, http::Error> request_friend(
  db::Transaction& transaction,
  std::int64_t user_id,
  std::int64_t target_user_id,
  const sim::Clock& clock
);

// 確定しているフレンド申請を、すべて消す。フレンドの関係は変えない。
// ユーザーの行をロックしないので、処理中の申請を待たない。
// その申請は、あとで確定すると残る。
void clear_friend_requests(db::Transaction& transaction);

// トークンのユーザーから、本文の target_user_id のユーザーに、
// フレンド申請を送る処理を作る。
// 注入した遅延は、行のロックを放したあとに待つ。
// 201、409、422 で待つ。
// 400、401、404 と、注入した DB の失敗の 500 では待たない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler friend_request_handler(const sim::Clock& clock);
server::Handler friend_request_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::friends
