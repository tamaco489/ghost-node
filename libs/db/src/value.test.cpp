#include "ghost/db/value.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>

#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

using namespace std::chrono_literals;

constexpr Timestamp kTime = std::chrono::sys_days{2026y / 1 / 2} + 3us;

// 黙って別の型の値になるものは、引数に書けない
static_assert(!std::is_constructible_v<Value, bool>);
static_assert(!std::is_constructible_v<Value, char>);
static_assert(!std::is_constructible_v<Value, unsigned>);
static_assert(!std::is_constructible_v<Value, double>);
static_assert(!std::is_constructible_v<Value, std::nullptr_t>);
// マイクロ秒より細かい時刻は、黙って切り捨てない
static_assert(!std::is_constructible_v<
              Value,
              std::chrono::sys_time<std::chrono::nanoseconds>>);

TEST(ValueTest, ReturnsValueOfSameType) {
  EXPECT_EQ(Value(7).get<std::int32_t>(), 7);
  EXPECT_EQ(Value(std::int64_t{8}).get<std::int64_t>(), 8);
  EXPECT_EQ(Value("apple").get<std::string>(), "apple");
  EXPECT_TRUE(Value(kTime).get<Timestamp>() == kTime);
}

TEST(ValueTest, ConvertsMillisecondsWithoutLoss) {
  const std::chrono::sys_time<std::chrono::milliseconds> time{1234ms};
  EXPECT_TRUE(Value(time).get<Timestamp>() == Timestamp{1234000us});
}

TEST(ValueTest, RejectsReadingNullAsValue) {
  const Value value{std::optional<std::int32_t>()};
  EXPECT_TRUE(value.is_null());
  EXPECT_THROW((void)value.get<std::int32_t>(), ValueError);
  EXPECT_EQ(value.get_optional<std::int32_t>(), std::nullopt);
}

TEST(ValueTest, RejectsReadingAsAnotherType) {
  EXPECT_THROW((void)Value(7).get<std::int64_t>(), ValueError);
  EXPECT_THROW((void)Value("7").get<std::int32_t>(), ValueError);
  EXPECT_THROW((void)Value(7).get_optional<std::string>(), ValueError);
  EXPECT_THROW(
    (void)Value(std::optional<std::string>()).get_optional<std::int32_t>(),
    ValueError
  );
}

TEST(ErrorTest, KeepsSqlstateAndConnectionLost) {
  const Error error("失敗", "55P03", false);
  EXPECT_EQ(error.sqlstate(), "55P03");
  EXPECT_FALSE(error.connection_lost());
  EXPECT_STREQ(error.what(), "失敗 (SQLSTATE 55P03)");

  const Error lost("失敗", "", true);
  EXPECT_EQ(lost.sqlstate(), "");
  EXPECT_TRUE(lost.connection_lost());
  EXPECT_STREQ(lost.what(), "失敗");
}

}  // namespace
}  // namespace ghost::db
