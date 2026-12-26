#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "ghost/db/value.hpp"

namespace ghost::db {

// 型の番号。libpq の Oid と同じ型。組み込みの型の番号は変わらない。
// DOC: https://github.com/postgres/postgres/blob/REL_18_STABLE/src/include/catalog/pg_type.dat
using TypeOid = unsigned int;
inline constexpr TypeOid kBigintOid = 20;
inline constexpr TypeOid kIntOid = 23;
inline constexpr TypeOid kTextOid = 25;
inline constexpr TypeOid kTimestamptzOid = 1184;

struct EncodedValue {
  TypeOid type;
  // NULL なら値がない
  std::optional<std::string> bytes;
};

// PostgreSQL のバイナリー形式との変換。
//
// テキスト形式と違い、日時の書式が DateStyle と TimeZone の設定で変わらない。
// 文字列の長さも渡すので、途中の NUL で切れず、サーバーが誤りとして返す。
// 整数はネットワークバイトオーダーにする。
// timestamptz は、
// 2000-01-01 00:00:00 UTC からのマイクロ秒を 64 ビットの整数にしたもの。
// DOC: https://www.postgresql.org/docs/18/libpq-exec.html
// DOC: https://github.com/postgres/postgres/blob/REL_18_STABLE/src/backend/utils/adt/timestamp.c

// 表せない日時なら ValueError を投げる。
[[nodiscard]] EncodedValue encode(const Value& value);

// bytes は、NULL なら値がない。
// 扱わない型、長さの誤り、無限の日時なら ValueError を投げる。
[[nodiscard]] Value decode(TypeOid type, std::optional<std::string_view> bytes);

}  // namespace ghost::db
