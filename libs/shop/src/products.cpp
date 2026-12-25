#include "ghost/shop/products.hpp"

#include "ghost/db/error.hpp"
#include "ghost/master/no_data.hpp"

namespace ghost::shop {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

db::Result read_rows(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    db::Result result =
        transaction->execute("SELECT id, paid_gems FROM products", {});
    transaction->commit();
    return result;
  } catch (const db::Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      master::throw_no_data("商品のマスターの表 (products) がない");
    }
    throw;
  }
}

}  // namespace

Products::Products(db::Connection& connection) {
  const db::Result result = read_rows(connection);
  if (result.rows.empty()) {
    master::throw_no_data("商品のマスター (products) が 1 件もない");
  }
  for (const db::Row& row : result.rows) {
    paid_gems_.emplace(row.at(0).get<std::string>(),
                       row.at(1).get<std::int64_t>());
  }
}

std::optional<std::int64_t> Products::find_paid_gems(
    std::string_view product_id) const {
  const auto found = paid_gems_.find(product_id);
  if (found == paid_gems_.end()) {
    return std::nullopt;
  }
  return found->second;
}

}  // namespace ghost::shop
