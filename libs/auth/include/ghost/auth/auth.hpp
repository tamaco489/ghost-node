#pragma once

#include <cstdint>
#include <string>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::auth {

// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error をそのまま投げる。
// 期限が時刻として読めない値 (infinity など) のときは、
// ghost::db::ValueError をそのまま投げる。
// now には、sim::Clock の値を渡す。now が期限と同じか後なら、切れている。
// 返す Error は、どれも WWW-Authenticate を付けた 401 になる。

// ユーザーを特定できないときのエラー。code は unauthorized。
[[nodiscard]] http::Error unauthorized();

// Authorization ヘッダーの値からユーザーを特定し、user_id を返す。
// authorization には、Request::find_header の戻り値をそのまま渡す。
// nullptr は、ヘッダーがないことを表す。
//
// 行をロックせずに期限を読む。
// ほかのトランザクションが行をロックしていても、待たない。
//
// 失敗の code は、unauthorized か token_expired。
[[nodiscard]] std::variant<std::int64_t, http::Error> authenticate(
    db::Transaction& transaction, const std::string* authorization,
    sim::Clock::TimePoint now);

struct RefreshedToken {
  std::string access_token;
  sim::Clock::TimePoint expires_at;
};

// user_id のユーザーのアクセストークンの期限を、
// 今の期限にかかわらず now の 24 時間後にする。
// リフレッシュトークンの期限は変えない。
// 返した期限は、呼ぶ側が確定するまで有効にならない。
//
// ユーザーの行をロックするので、ほかのトランザクションがロックしていれば待つ。
// now は待つ前の値のまま使う。
// 同じユーザーの更新が重なると、あとに確定したほうの期限が残る。
//
// 失敗の code は、unauthorized (ユーザーがいない) か refresh_token_expired。
// リフレッシュトークンの形は、呼ぶ側が先に確かめて user_id にする。
// 形の誤りも code は unauthorized だが、ここからは返らない。
// そのため、呼ぶ側で区別できる。
[[nodiscard]] std::variant<RefreshedToken, http::Error> refresh(
    db::Transaction& transaction, std::int64_t user_id,
    sim::Clock::TimePoint now);

// ユーザーの行を FOR UPDATE でロックする。
// ほかのトランザクションがロックしていれば待ち、
// トランザクションが終わるまで持つ。
// ユーザーがいなければ、何もロックせずに false を返す。
//
// 複数のユーザーをロックするときは、デッドロックを防ぐため、
// user_id の小さい順に呼ぶ。
[[nodiscard]] bool lock_user(db::Transaction& transaction,
                             std::int64_t user_id);

}  // namespace ghost::auth
