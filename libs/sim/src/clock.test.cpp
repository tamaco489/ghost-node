#include "ghost/sim/clock.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <string_view>

namespace ghost::sim {
namespace {

TEST(SystemClockTest, ReturnsCurrentSystemTime) {
  // OS の時刻は、補正で戻ることがある。
  // 順序ではなく、大きくずれていないことを見る
  constexpr auto kTolerance = std::chrono::hours{1};
  const SystemClock system_clock;
  const Clock& clock = system_clock;

  // NOLINTBEGIN(bugprone-unsafe-functions): 本物の時刻と比べる
  const auto before = std::chrono::system_clock::now();
  const auto actual = clock.now();
  const auto after = std::chrono::system_clock::now();
  // NOLINTEND(bugprone-unsafe-functions)

  EXPECT_GE(actual, before - kTolerance);
  EXPECT_LE(actual, after + kTolerance);
}

TEST(JapanDateTest, ChangesAtFifteenOClockUtc) {
  using namespace std::chrono_literals;
  constexpr Clock::TimePoint kMidnight =
      std::chrono::sys_days{2026y / 1 / 1} + 15h;

  EXPECT_TRUE(japan_date(kMidnight - 1ms) == 2026y / 1 / 1);
  EXPECT_TRUE(japan_date(kMidnight) == 2026y / 1 / 2);
}

TEST(JapanDateTest, ChangesAtFifteenOClockUtcBefore1970) {
  using namespace std::chrono_literals;
  constexpr Clock::TimePoint kMidnight =
      std::chrono::sys_days{1969y / 12 / 30} + 15h;

  EXPECT_TRUE(japan_date(kMidnight - 1ms) == 1969y / 12 / 30);
  EXPECT_TRUE(japan_date(kMidnight) == 1969y / 12 / 31);
}

TEST(ToUtcTextTest, WritesUtcWithMilliseconds) {
  using namespace std::chrono_literals;
  constexpr Clock::TimePoint kMidnight = std::chrono::sys_days{2026y / 1 / 2};

  EXPECT_EQ(to_utc_text(kMidnight), "2026-01-02T00:00:00.000Z");
  EXPECT_EQ(to_utc_text(kMidnight + 13h + 4min + 5s + 6ms),
            "2026-01-02T13:04:05.006Z");
  EXPECT_EQ(to_utc_text(kMidnight - 1ms), "2026-01-01T23:59:59.999Z");
}

TEST(ParseRfc3339Test, ReadsTimeAsUtcMilliseconds) {
  struct Case {
    std::string_view text;
    std::string_view expected;
  };
  for (const auto& [text, expected] : {
           Case{"2026-12-24T12:00:00+09:00", "2026-12-24T03:00:00.000Z"},
           Case{"2026-12-24T03:04:05Z", "2026-12-24T03:04:05.000Z"},
           Case{"2026-12-24t03:04:05z", "2026-12-24T03:04:05.000Z"},
           Case{"2026-12-31T23:30:00-05:45", "2027-01-01T05:15:00.000Z"},
           Case{"2026-01-01T00:00:00+23:59", "2025-12-31T00:01:00.000Z"},
           Case{"2026-01-01T00:00:00-00:00", "2026-01-01T00:00:00.000Z"},
           Case{"2026-01-01T00:00:00.5Z", "2026-01-01T00:00:00.500Z"},
           Case{"2026-01-01T00:00:00.05Z", "2026-01-01T00:00:00.050Z"},
           Case{"2026-01-01T00:00:00.1239999999999999999999999+00:00",
                "2026-01-01T00:00:00.123Z"},
           // 1970 年より前も、0 に向けて丸めず、切り捨てる
           Case{"1969-12-31T23:59:59.9999Z", "1969-12-31T23:59:59.999Z"},
           Case{"2024-02-29T23:59:59Z", "2024-02-29T23:59:59.000Z"},
           Case{"0000-02-29T00:00:00Z", "0000-02-29T00:00:00.000Z"},
           Case{"9999-12-31T23:59:59.999Z", "9999-12-31T23:59:59.999Z"},
       }) {
    SCOPED_TRACE(text);
    const auto time = parse_rfc3339(text);
    EXPECT_EQ(time ? to_utc_text(*time) : "", expected);
  }
}

TEST(ParseRfc3339Test, RejectsMalformedOrNonexistentTime) {
  for (const std::string_view text : {"",
                                      "2026",
                                      "2026-12-24",
                                      "2026-12-24T12:00:00",
                                      "2026-12-24T12:00:00.123",
                                      "2026-12-24T12:00Z",
                                      "2026-12-24 12:00:00Z",
                                      "2026-12-24T12:00:00.Z",
                                      "2026-12-24T12:00:00,5Z",
                                      "2026-12-24T12:00:00.1.2Z",
                                      "2026-12-24T12:00:00+0900",
                                      "2026-12-24T12:00:00+09",
                                      "2026-12-24T12:00:00+9:00",
                                      "2026-12-24T12:00:00+24:00",
                                      "2026-12-24T12:00:00+09:60",
                                      "2026-12-24T12:00:00Zx",
                                      "2026-12-24T12:00:00Z ",
                                      " 2026-12-24T12:00:00Z",
                                      "2026-12-24T12:00:00 Z",
                                      "2026-12-24T12:00:00JST",
                                      "26-12-24T12:00:00Z",
                                      "12026-12-24T12:00:00Z",
                                      "-026-12-24T12:00:00Z",
                                      "2026-1-24T12:00:00Z",
                                      "2026-+1-24T12:00:00Z",
                                      "2026/12/24T12:00:00Z",
                                      "2026-12-24T12-00-00Z",
                                      "2026-02-29T00:00:00Z",
                                      "2100-02-29T00:00:00Z",
                                      "2026-04-31T00:00:00Z",
                                      "2026-00-01T00:00:00Z",
                                      "2026-13-01T00:00:00Z",
                                      "2026-01-00T00:00:00Z",
                                      "2026-01-32T00:00:00Z",
                                      "2026-01-01T24:00:00Z",
                                      "2026-01-01T00:60:00Z",
                                      "2016-12-31T23:59:60Z"}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(parse_rfc3339(text), std::nullopt);
  }
}

}  // namespace
}  // namespace ghost::sim
