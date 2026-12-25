#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::room {

// ルームの割り当てを表す、注入の対象の名前。メトリクスの target にも使う。
inline constexpr std::string_view kAllocatorTarget = "room_allocator";

// 作成の本文の capacity の範囲と既定値。
inline constexpr std::int32_t kMinCapacity = 2;
inline constexpr std::int32_t kMaxCapacity = 8;
inline constexpr std::int32_t kDefaultCapacity = 4;

// 割り当てるゲームサーバーの数。server_address の番号は 1 からこの数まで。
inline constexpr std::int64_t kGameServers = 16;

struct Member {
  std::int64_t user_id;
  std::string name;
  sim::Clock::TimePoint joined_at;
};

// ルームの現在の状態。
struct Room {
  std::int64_t id;
  std::int64_t owner_user_id;
  std::int32_t capacity;
  // joined_at、user_id の昇順
  std::vector<Member> members;
  std::string server_address;
  sim::Clock::TimePoint created_at;
};

// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// Error を返したときは、呼ぶ側が確定せずに取り消す。
// DB の失敗では ghost::db::Error を、そのまま投げる。

// ルーム 1 つの状態を読む。行はロックしない。
// ルームがなければ、404 の room_not_found を返す。
[[nodiscard]] std::variant<Room, http::Error> read_room(
    db::Transaction& transaction, std::int64_t id);

// user_id のユーザーが、どこかのルームにいるか。行はロックしない。
[[nodiscard]] bool is_in_room(db::Transaction& transaction,
                              std::int64_t user_id);

// owner_user_id のユーザーが作ったルームを足し、そのユーザーを参加させる。
// clock を 1 回だけ読み、作成と参加の日時にする。users の行はロックしない。
//
// すでにどこかのルームにいれば、409 の already_in_room を返す。足したルームは、
// 呼ぶ側が取り消す。
[[nodiscard]] std::variant<Room, http::Error> create_room(
    db::Transaction& transaction, std::int64_t owner_user_id,
    std::int32_t capacity, const std::string& server_address,
    const sim::Clock& clock);

// user_id のユーザーを、ルームに参加させる。
//
// ルームの行をロックし、トランザクションが終わるまで持つ。ロックを取った直後に
// wait_in_lock を 1 回だけ呼び、戻ってから clock を 1 回だけ読む。
// users の行はロックしない。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - ルームがない: 404 の room_not_found。wait_in_lock を呼ばない
// - どこかのルームに参加済み: 409 の already_in_room
// - 定員に達している: 409 の room_full
[[nodiscard]] std::variant<Room, http::Error> join(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    const sim::Clock& clock, const std::function<void()>& wait_in_lock);

// すべてのルームと参加者を消す。ルームの行は、番号の昇順にロックする。
void restore_rooms(db::Transaction& transaction);

// 割り当てたゲームサーバーの接続先 (例: game-07.example.internal:7777)。
// number は 1 から kGameServers まで。
[[nodiscard]] std::string server_address(std::int64_t number);

// トークンのユーザーが、本文の capacity のルームを作る処理を作る。
//
// 次の順に進む。
// 1. 認証と本文の検査。すでにルームにいれば、ここで 409 を返し、割り当てを
//    呼ばない
// 2. ルームの割り当て (kAllocatorTarget) の遅延を、ワーカーも接続も持たずに
//    ループのタイマーで待つ。失敗なら、503 の room_server_unavailable を、5 の
//    遅延を待ってから返す
// 3. DB の障害を引き、遅延をループのタイマーで待つ。失敗なら 500 を返す
// 4. 一般用のワーカーで、ルームを足して確定する。割り当てを待つ間にほかの
//    ルームに入っていれば、取り消して 409 にする
// 5. 注入したエンドポイントの遅延を、ループのタイマーで待ってから、201 か 4 の
//    409 を返す
//
// clock と random は参照を持ち続けるので、処理を登録した Server
// より長く生かす。
[[nodiscard]] server::Handler create_handler(const sim::Clock& clock,
                                             sim::Random& random);
server::Handler create_handler(const sim::Clock&& clock,
                               sim::Random& random) = delete;

// トークンのユーザーが、パスの room_id のルームの状態を読む処理を作る。
// 一般用のワーカーで動かす。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler room_handler(const sim::Clock& clock);
server::Handler room_handler(const sim::Clock&& clock) = delete;

// トークンのユーザーを、パスの room_id のルームに参加させる処理を作る。
// 注入した遅延は、ルームの行をロックしたまま、競合用のワーカーで待つ。
// 200 と 409 で待ち、400、401、404 では待たない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler join_handler(const sim::Clock& clock);
server::Handler join_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::room
