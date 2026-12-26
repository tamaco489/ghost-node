#pragma once

#include <optional>
#include <string_view>

#include "ghost/sim/clock.hpp"

namespace ghost::sim {

// RFC 3339 の日時を読む (例: 2026-12-24T12:00:00+09:00、
// 2026-12-24T03:00:00.123Z)。ミリ秒より下は切り捨てる。
//
// 形が違うもの、存在しない日付や時刻、時差のないものは nullopt にする。
// うるう秒 (60 秒) も、TimePoint で表せないので nullopt にする。
// 年は 0〜9999 で、時差を引いたあとは、その外に 1 日だけはみ出すことがある。
// to_utc_text に渡す前に、範囲を確かめる。
[[nodiscard]] std::optional<Clock::TimePoint> parse_rfc3339(
    std::string_view text);

}  // namespace ghost::sim
