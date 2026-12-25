#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace ghost::sim {

// 差し替えられる現在時刻。タイムアウトや遅延の測定には使わず、
// std::chrono::steady_clock を使う。
class Clock {
 public:
  using TimePoint = std::chrono::sys_time<std::chrono::milliseconds>;

  Clock() = default;
  virtual ~Clock() = default;

  Clock(const Clock&) = delete;
  Clock& operator=(const Clock&) = delete;
  Clock(Clock&&) = delete;
  Clock& operator=(Clock&&) = delete;

  [[nodiscard]] virtual TimePoint now() const = 0;
};

// OS の時刻を返す実物。ミリ秒より下は切り捨てる。
class SystemClock final : public Clock {
 public:
  [[nodiscard]] TimePoint now() const override;
};

// 日本時間 (UTC +9 時間に固定) の日付を返す。
// 年が std::chrono::year で表せる範囲 (-32767〜32767) の時刻を渡す。
[[nodiscard]] std::chrono::year_month_day japan_date(Clock::TimePoint time);

// API の応答に書く形にする。UTC で、いつもミリ秒まで書く
// (例: 2026-12-24T04:00:00.000Z)。
// 年が 0〜9999 の時刻を渡す。
[[nodiscard]] std::string to_utc_text(Clock::TimePoint time);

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
