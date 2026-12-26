#include "ghost/sim/rfc3339.hpp"

#include <algorithm>
#include <cstddef>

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
    const std::string_view::iterator end =
      std::ranges::find_if_not(rest_, is_digit);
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

// Z か、+09:00 のような時差を読む。Z は、小文字でもよい。
// 符号と範囲が正しくなければ nullopt を返す。
// 桁と区切りの誤りは、reader の失敗として残る。
std::optional<std::chrono::minutes> read_offset(Reader& reader) {
  const char sign = reader.take();
  if (sign == 'Z' || sign == 'z') {
    return std::chrono::minutes{0};
  }
  if (sign != '+' && sign != '-') {
    return std::nullopt;
  }
  const std::chrono::hours hour{reader.digits(2)};
  reader.expect(':');
  const std::chrono::minutes minute{reader.digits(2)};
  if (!is_hour_and_minute(hour, minute)) {
    return std::nullopt;
  }
  const std::chrono::minutes offset = hour + minute;
  return sign == '-' ? -offset : offset;
}

}  // namespace

// DOC: https://www.rfc-editor.org/rfc/rfc3339.html#section-5.6
std::optional<Clock::TimePoint> parse_rfc3339(std::string_view text) {
  Reader reader(text);
  const std::chrono::year year{reader.digits(4)};
  reader.expect('-');
  const std::chrono::month month{static_cast<unsigned>(reader.digits(2))};
  reader.expect('-');
  const std::chrono::day day{static_cast<unsigned>(reader.digits(2))};
  // T は、小文字でもよい
  const char separator = reader.take();
  const std::chrono::hours hour{reader.digits(2)};
  reader.expect(':');
  const std::chrono::minutes minute{reader.digits(2)};
  reader.expect(':');
  const std::chrono::seconds second{reader.digits(2)};
  const std::chrono::milliseconds fraction = reader.fraction();
  const std::optional<std::chrono::minutes> offset = read_offset(reader);
  if (!offset) {
    return std::nullopt;
  }

  const std::chrono::year_month_day date{year, month, day};
  if (!reader.succeeded() || (separator != 'T' && separator != 't') ||
      !date.ok() || !is_hour_and_minute(hour, minute) ||
      second >= std::chrono::seconds{60}) {
    return std::nullopt;
  }
  return std::chrono::sys_days{date} + hour + minute + second + fraction -
         *offset;
}

}  // namespace ghost::sim
