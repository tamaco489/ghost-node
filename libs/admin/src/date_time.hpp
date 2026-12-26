#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::admin {

// 設定できる時刻は、kClockBegin 以上 kClockEnd 未満。
//
// - DB の timestamptz (紀元前 4713 年〜294276 年) に、余裕を持って入る
// - 1970 年より前は、使う場面がなく、負の数の丸めの誤りを招くだけなので断る
// - 応答の日時は年を 4 桁で書く。
//   offset のあと実時間と同じ速さで進む分と、今の時刻に足して作る期限がある。
//   どちらも 9999 年を超えないように、1000 年空ける
inline constexpr sim::Clock::TimePoint kClockBegin =
    std::chrono::sys_days{std::chrono::year{1970} / 1 / 1};
inline constexpr sim::Clock::TimePoint kClockEnd =
    std::chrono::sys_days{std::chrono::year{9000} / 1 / 1};

// kClockBegin 以上 kClockEnd 未満か。
[[nodiscard]] bool is_in_clock_range(sim::Clock::TimePoint time);

// is_in_clock_range の範囲を、エラーの文章に入れる形にしたもの。
[[nodiscard]] std::string clock_range_text();

// 本文の日時の項目 name の値 text を読む。
// RFC 3339 の形でないか、範囲の外なら、400 の invalid_parameter を返す。
[[nodiscard]] std::variant<sim::Clock::TimePoint, http::Error> parse_date_time(
    std::string_view name, const std::string& text);

// 省略できる項目を読む。text に値がなければ nullopt を返す。
[[nodiscard]] std::variant<std::optional<sim::Clock::TimePoint>, http::Error>
parse_optional_date_time(std::string_view name,
                         const std::optional<std::string>& text);

// 本文の日付の項目 name の値 text を読む。
// 次のときは、400 の invalid_parameter を返す。
// - YYYY-MM-DD の形の、存在する日付でない
// - その日の 0 時 (UTC) が is_in_clock_range の範囲の外
[[nodiscard]] std::variant<std::chrono::sys_days, http::Error> parse_date(
    std::string_view name, const std::string& text);

}  // namespace ghost::admin
