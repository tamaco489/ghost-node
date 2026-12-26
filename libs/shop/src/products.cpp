#include "ghost/shop/products.hpp"

#include <memory>

#include "ghost/db/loaded_table.hpp"

namespace ghost::shop {
namespace {

db::Result read_rows(db::Connection& connection) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  db::Result result = db::execute_on_loaded_table(
    *transaction, "SELECT id, paid_gems FROM products",
    "商品のマスターの表 (products) がない"
  );
  transaction->commit();
  return result;
}

}  // namespace

Products::Products(db::Connection& connection) {
  const db::Result result = read_rows(connection);
  if (result.rows.empty()) {
    db::throw_no_data("商品のマスター (products) が 1 件もない");
  }
  for (const db::Row& row : result.rows) {
    paid_gems_.emplace(
      row.at(0).get<std::string>(), row.at(1).get<std::int64_t>()
    );
  }
}

std::optional<std::int64_t> Products::find_paid_gems(
  std::string_view product_id
) const {
  const std::map<std::string, std::int64_t, std::less<>>::const_iterator found =
    paid_gems_.find(product_id);
  if (found == paid_gems_.end()) {
    return std::nullopt;
  }
  return found->second;
}

}  // namespace ghost::shop
