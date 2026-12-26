#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/login_bonus/state.hpp"

namespace ghost::admin {

// 本文の last_login_bonus_date と login_bonus_consecutive_days。
// 日付は、まだ確かめていない。
struct LoginBonusInput {
  // false なら、日付を変えない
  bool has_date;
  // has_date が true で値がなければ、null
  std::optional<std::string> date;
  std::optional<std::int64_t> consecutive_days;
};

// ログインボーナスの状態の変更。
struct LoginBonusChange {
  // false なら、last_date を使わず、日付を変えない
  bool changes_date;
  std::optional<std::chrono::sys_days> last_date;
  // なければ変えない
  std::optional<std::int32_t> consecutive_days;
};

// body の 2 つの項目を読む。
// 誤りは body が覚えるので、値を使う前に body.finish() を呼ぶ。
[[nodiscard]] LoginBonusInput read_login_bonus(http::JsonBody& body);

// 日付を確かめ、変更にする。
// 日付だけを書いたときの日数は、日付があれば 1、null なら 0 にする。
// どちらの項目もなければ nullopt を返す。
// 日付に誤りがあれば、400 の invalid_parameter を返す。
[[nodiscard]] std::variant<std::optional<LoginBonusChange>, http::Error>
to_login_bonus_change(const LoginBonusInput& input);

// 今の状態 state を変えたあとの状態を返す。
// 日付があるのに日数が 0 になるなら、400 の invalid_parameter を返す。
[[nodiscard]] std::variant<login_bonus::State, http::Error> change_login_bonus(
  const login_bonus::State& state,
  const LoginBonusChange& change
);

}  // namespace ghost::admin
