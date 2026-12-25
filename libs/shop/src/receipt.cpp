#include "ghost/shop/receipt.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>

#include "ghost/auth/auth.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/wallet/balance.hpp"

namespace ghost::shop {
namespace {

constexpr std::size_t kMaxReceiptLength = 256;

bool is_valid_text(const std::string& receipt) {
  return !receipt.empty() && receipt.size() <= kMaxReceiptLength &&
         std::ranges::all_of(receipt,
                             [](char c) { return c >= '!' && c <= '~'; });
}

http::Error invalid_receipt() {
  return {.status = 422,
          .code = "invalid_receipt",
          .message =
              "receipt must be a known product ID, a colon, and a unique "
              "string"};
}

http::Error already_used() {
  return {.status = 409,
          .code = "receipt_already_used",
          .message = "receipt has already been used"};
}

}  // namespace

std::variant<Receipt, http::Error> parse_receipt(const std::string& body,
                                                 const Products& products) {
  http::JsonBody fields(body);
  std::string store = fields.required_string("store");
  std::string receipt = fields.required_string("receipt");
  if (auto error = fields.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  if (store != "apple" && store != "google") {
    return http::invalid_parameter(R"(store must be "apple" or "google")");
  }
  if (!is_valid_text(receipt)) {
    return http::invalid_parameter(
        "receipt must be 1 to 256 printable ASCII characters without spaces");
  }

  const std::size_t colon = receipt.find(':');
  if (colon == std::string::npos || colon + 1 == receipt.size()) {
    return invalid_receipt();
  }
  std::string product_id = receipt.substr(0, colon);
  const auto paid_gems = products.find_paid_gems(product_id);
  if (!paid_gems) {
    return invalid_receipt();
  }
  return Receipt{.store = std::move(store),
                 .receipt = std::move(receipt),
                 .product_id = std::move(product_id),
                 .paid_gems = *paid_gems};
}

std::optional<http::Error> find_used(db::Transaction& transaction,
                                     const Receipt& receipt) {
  const db::Result used = transaction.execute(
      "SELECT 1 FROM receipts WHERE store = $1 AND receipt = $2",
      {receipt.store, receipt.receipt});
  if (!used.rows.empty()) {
    return already_used();
  }
  return std::nullopt;
}

std::variant<wallet::Balance, http::Error> use_receipt(
    db::Transaction& transaction, std::int64_t user_id, const Receipt& receipt,
    const sim::Clock& clock) {
  if (!auth::lock_user(transaction, user_id)) {
    // ストアを待つ間に、ほかのトランザクションがユーザーを消した
    return auth::unauthorized();
  }
  // 先に確かめても、待つ間に同じレシートが使われることがある。主キーで決める
  // DOC: https://www.postgresql.org/docs/18/sql-insert.html
  const db::Result inserted = transaction.execute(
      "INSERT INTO receipts (store, receipt, user_id, product_id, "
      "granted_paid_gems, verified_at) VALUES ($1, $2, $3, $4, $5, $6) "
      "ON CONFLICT (store, receipt) DO NOTHING",
      {receipt.store, receipt.receipt, user_id, receipt.product_id,
       receipt.paid_gems, clock.now()});
  if (inserted.affected_rows == 0) {
    return already_used();
  }
  wallet::Balance balance = wallet::read_balance(transaction, user_id);
  balance.paid_gems += receipt.paid_gems;
  wallet::change_balance(transaction, user_id,
                         {.paid_gems = balance.paid_gems});
  return balance;
}

void clear_receipts(db::Transaction& transaction) {
  transaction.execute("DELETE FROM receipts", {});
}

}  // namespace ghost::shop
