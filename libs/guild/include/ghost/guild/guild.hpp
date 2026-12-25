#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::guild {

// 状態に載せるメンバーの上限。
inline constexpr std::int32_t kMaxListedMembers = 100;

struct Member {
  std::int64_t user_id;
  std::string name;
  sim::Clock::TimePoint joined_at;
};

// ギルドの現在の状態。
struct Guild {
  std::int64_t id;
  std::string name;
  std::int32_t capacity;
  std::int32_t member_count;
  std::int64_t shared_coins;
  // joined_at、user_id の昇順で、先頭の kMaxListedMembers 人まで
  std::vector<Member> members;
};

// 加入した結果。
struct Membership {
  std::int64_t guild_id;
  std::int32_t member_count;
  std::int32_t capacity;
  sim::Clock::TimePoint joined_at;
};

// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。

// ギルド 1 つの状態を読む。行はロックしない。
// ギルドがなければ、404 の guild_not_found を返す。
[[nodiscard]] std::variant<Guild, http::Error> read_guild(
    db::Transaction& transaction, std::int64_t id);

// user_id のユーザーを、ギルドに加入させる。
//
// ギルドの行をロックし、トランザクションが終わるまで持つ。ロックを取った直後に
// wait_in_lock を 1 回だけ呼び、戻ってから clock を 1 回だけ読む。
// users の行はロックしない。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - ギルドがない: 404 の guild_not_found。wait_in_lock を呼ばない
// - どこかのギルドに加入済み: 409 の already_in_guild
// - 定員に達している: 409 の guild_full
[[nodiscard]] std::variant<Membership, http::Error> join(
    db::Transaction& transaction, std::int64_t id, std::int64_t user_id,
    const sim::Clock& clock, const std::function<void()>& wait_in_lock);

// すべてのギルドのメンバーを消し、人数を 0、共有のコインを初期値に戻す。
// ギルドの行は、番号の昇順にロックする。
void restore_guilds(db::Transaction& transaction);

// トークンのユーザーが、パスの guild_id のギルドの状態を読む処理を作る。
// 一般用のワーカーで動かす。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler guild_handler(const sim::Clock& clock);
server::Handler guild_handler(const sim::Clock&& clock) = delete;

// トークンのユーザーを、パスの guild_id のギルドに加入させる処理を作る。
// 注入した遅延は、ギルドの行をロックしたまま、競合用のワーカーで待つ。
// 200 と 409 で待ち、400、401、404 では待たない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler join_handler(const sim::Clock& clock);
server::Handler join_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::guild
