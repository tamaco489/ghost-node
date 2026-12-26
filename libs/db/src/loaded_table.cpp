#include "ghost/db/loaded_table.hpp"

#include <stdexcept>
#include <string_view>

#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

}  // namespace

void throw_no_data(const std::string& reason) {
  throw std::runtime_error(
    reason + "。just db-load all でデータを入れてから、もう一度起動する"
  );
}

// sql と missing を取り違えると、単体テストで案内の文が合わなくなるので、
// 型を分けない
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
Result execute_on_loaded_table(
  Transaction& transaction,
  const std::string& sql,
  const std::string& missing
) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  try {
    return transaction.execute(sql, {});
  } catch (const Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      throw_no_data(missing);
    }
    throw;
  }
}

}  // namespace ghost::db
