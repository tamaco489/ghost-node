#include "ghost/sim/clock.hpp"

#include <algorithm>
#include <cstddef>
#include <format>

namespace ghost::sim {
namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// 文字列の先頭から順に読む。1 度でも合わなければ、あとはすべて失敗する。
class Reader {
 public:
  explicit Reader(std::string_view text) : rest_(text) {}

  // ちょうど count 桁の数字。失敗したら 0 を返す
  int digits(std::size_t count) {
    int value = 0;
    for (std::size_t i = 0; i < count; ++i) {
      const char c = take();
      if (!is_digit(c)) {
        failed_ = true;
        return 0;
      }
      value = value * 10 + (c - '0');
    }
    return value;
  }

  void expect(char c) { failed_ = take() != c || failed_; }

  // 次の文字を読む。残りがなければ失敗し、'\0' を返す
  char take() {
    if (rest_.empty()) {
      failed_ = true;
      return '\0';
    }
    const char c = rest_.front();
    rest_.remove_prefix(1);
    return c;
  }

  // 秒の小数があれば、ミリ秒より下を切り捨てて読む
  std::chrono::milliseconds fraction() {
    if (!rest_.starts_with('.')) {
      return {};
    }
    rest_.remove_prefix(1);
    const auto end = std::ranges::find_if_not(rest_, is_digit);
    const auto length = static_cast<std::size_t>(end - rest_.begin());
    failed_ = failed_ || length == 0;
    int value = 0;
    for (std::size_t i = 0; i < 3; ++i) {
      value = value * 10 + (i < length ? rest_[i] - '0' : 0);
    }
    rest_.remove_prefix(length);
    return std::chrono::milliseconds{value};
  }

  // すべて読み終え、1 度も失敗していないか
  [[nodiscard]] bool succeeded() const { return !failed_ && rest_.empty(); }

 private:
  std::string_view rest_;
  bool failed_ = false;
};

// 0〜23 時と 0〜59 分か
bool is_hour_and_minute(std::chrono::hours hour, std::chrono::minutes minute) {
  return hour < std::chrono::hours{24} && minute < std::chrono::minutes{60};
}

}  // namespace

Clock::TimePoint SystemClock::now() const {
  return std::chrono::floor<TimePoint::duration>(
      // NOLINTNEXTLINE(bugprone-unsafe-functions): 本物の時刻は、ここだけで読む
      std::chrono::system_clock::now());
}

std::chrono::year_month_day japan_date(Clock::TimePoint time) {
  constexpr auto kOffset = std::chrono::hours{9};
  // time_point_cast は 0 に向けて丸めるので、1970 年より前の日付が 1 日ずれる
  // DOC: https://en.cppreference.com/w/cpp/chrono/time_point/floor
  return std::chrono::floor<std::chrono::days>(time + kOffset);
}

std::string to_utc_text(Clock::TimePoint time) {
  // %S は、時刻の型の細かさ (ミリ秒) まで書く
  // DOC: https://en.cppreference.com/w/cpp/chrono/system_clock/formatter
  return std::format("{:%Y-%m-%dT%H:%M:%S}Z", time);
}

// DOC: https://www.rfc-editor.org/rfc/rfc3339.html#section-5.6
std::optional<Clock::TimePoint> parse_rfc3339(std::string_view text) {
  Reader reader(text);
  const std::chrono::year year{reader.digits(4)};
  reader.expect('-');
  const std::chrono::month month{static_cast<unsigned>(reader.digits(2))};
  reader.expect('-');
  const std::chrono::day day{static_cast<unsigned>(reader.digits(2))};
  // T と Z は、小文字でもよい
  const char separator = reader.take();
  const std::chrono::hours hour{reader.digits(2)};
  reader.expect(':');
  const std::chrono::minutes minute{reader.digits(2)};
  reader.expect(':');
  const std::chrono::seconds second{reader.digits(2)};
  const std::chrono::milliseconds fraction = reader.fraction();

  std::chrono::minutes offset{0};
  const char sign = reader.take();
  if (sign == '+' || sign == '-') {
    const std::chrono::hours offset_hour{reader.digits(2)};
    reader.expect(':');
    const std::chrono::minutes offset_minute{reader.digits(2)};
    if (!is_hour_and_minute(offset_hour, offset_minute)) {
      return std::nullopt;
    }
    offset = offset_hour + offset_minute;
    if (sign == '-') {
      offset = -offset;
    }
  } else if (sign != 'Z' && sign != 'z') {
    return std::nullopt;
  }

  const std::chrono::year_month_day date{year, month, day};
  if (!reader.succeeded() || (separator != 'T' && separator != 't') ||
      !date.ok() || !is_hour_and_minute(hour, minute) ||
      second >= std::chrono::seconds{60}) {
    return std::nullopt;
  }
  return std::chrono::sys_days{date} + hour + minute + second + fraction -
         offset;
}

}  // namespace ghost::sim
