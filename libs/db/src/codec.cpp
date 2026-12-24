#include "codec.hpp"

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <variant>

#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

using std::chrono::microseconds;

// PostgreSQL の日時の起点。1970-01-01 からのマイクロ秒
constexpr std::int64_t kPostgresEpoch =
    std::chrono::duration_cast<microseconds>(
        std::chrono::sys_days{std::chrono::year{2000} / 1 / 1}
            .time_since_epoch())
        .count();

// 最小値と最大値は、-infinity と infinity を表す
constexpr std::int64_t kNegativeInfinity =
    std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t kPositiveInfinity =
    std::numeric_limits<std::int64_t>::max();

template <std::signed_integral T>
std::string encode_integer(T value) {
  auto bits = static_cast<std::make_unsigned_t<T>>(value);
  std::string bytes(sizeof(T), '\0');
  for (std::size_t i = sizeof(T); i > 0; --i) {
    bytes[i - 1] = static_cast<char>(bits & 0xFFU);
    bits >>= 8U;
  }
  return bytes;
}

template <std::signed_integral T>
T decode_integer(std::string_view bytes) {
  if (bytes.size() != sizeof(T)) {
    throw ValueError("値の長さが、型と合わない");
  }
  std::make_unsigned_t<T> bits = 0;
  for (const char byte : bytes) {
    bits = (bits << 8U) | static_cast<unsigned char>(byte);
  }
  return static_cast<T>(bits);
}

EncodedValue encode_as(TypeOid type, const std::string& value) {
  return {.type = type, .bytes = value};
}

EncodedValue encode_as(TypeOid type, std::signed_integral auto value) {
  return {.type = type, .bytes = encode_integer(value)};
}

EncodedValue encode_as(TypeOid type, Timestamp value) {
  const std::int64_t count = value.time_since_epoch().count();
  // 引いた結果が -infinity と同じ値になるものも除く
  if (count <= kNegativeInfinity + kPostgresEpoch) {
    throw ValueError("日時が、表せる範囲にない");
  }
  return encode_as(type, count - kPostgresEpoch);
}

Timestamp decode_timestamp(std::string_view bytes) {
  const auto count = decode_integer<std::int64_t>(bytes);
  if (count == kNegativeInfinity ||
      count > kPositiveInfinity - kPostgresEpoch) {
    throw ValueError("日時が無限か、表せる範囲にない");
  }
  return Timestamp(microseconds(count + kPostgresEpoch));
}

template <ValueType T>
constexpr TypeOid type_oid() {
  if constexpr (std::same_as<T, std::int32_t>) {
    return kIntOid;
  } else if constexpr (std::same_as<T, std::int64_t>) {
    return kBigintOid;
  } else if constexpr (std::same_as<T, std::string>) {
    return kTextOid;
  } else {
    return kTimestamptzOid;
  }
}

}  // namespace

EncodedValue encode(const Value& value) {
  return std::visit(
      []<ValueType T>(const std::optional<T>& data) -> EncodedValue {
        if (!data) {
          return {.type = type_oid<T>(), .bytes = std::nullopt};
        }
        return encode_as(type_oid<T>(), *data);
      },
      value.data());
}

Value decode(TypeOid type, std::optional<std::string_view> bytes) {
  switch (type) {
    case kIntOid:
      return bytes ? Value(decode_integer<std::int32_t>(*bytes))
                   : Value(std::optional<std::int32_t>());
    case kBigintOid:
      return bytes ? Value(decode_integer<std::int64_t>(*bytes))
                   : Value(std::optional<std::int64_t>());
    case kTextOid:
      return bytes ? Value(*bytes) : Value(std::optional<std::string>());
    case kTimestamptzOid:
      return bytes ? Value(decode_timestamp(*bytes))
                   : Value(std::optional<Timestamp>());
    default:
      throw ValueError("扱わない型の列 (OID " + std::to_string(type) +
                       ")。SQL で int、bigint、text、timestamptz に変換する");
  }
}

}  // namespace ghost::db
