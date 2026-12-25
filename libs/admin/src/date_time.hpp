#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::admin {

// kClockBegin 以上 kClockEnd 未満か。
[[nodiscard]] bool is_in_range(sim::Clock::TimePoint time);

// is_in_range の範囲を、エラーの文章に入れる形にしたもの。
[[nodiscard]] std::string range_text();

// 本文の日時の項目 name の値 text を読む。RFC 3339 の形でないか、範囲の外なら、
// 400 の invalid_parameter を返す。
[[nodiscard]] std::variant<sim::Clock::TimePoint, http::Error> parse_date_time(
    std::string_view name, const std::string& text);

// 省略できる項目を読む。text に値がなければ nullopt を返す。
[[nodiscard]] std::variant<std::optional<sim::Clock::TimePoint>, http::Error>
parse_optional_date_time(std::string_view name,
                         const std::optional<std::string>& text);

// 本文の日付の項目 name の値 text を読む。YYYY-MM-DD の形の、存在する日付で
// ないか、その日の 0 時 (UTC) が is_in_range の範囲の外なら、400 の
// invalid_parameter を返す。
[[nodiscard]] std::variant<std::chrono::sys_days, http::Error> parse_date(
    std::string_view name, const std::string& text);

}  // namespace ghost::admin
