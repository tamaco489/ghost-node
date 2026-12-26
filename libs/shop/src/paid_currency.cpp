#include "ghost/shop/paid_currency.hpp"

#include <optional>
#include <utility>

#include "ghost/auth/auth.hpp"
#include "ghost/history/history_entry.hpp"
#include "ghost/http/json_body.hpp"

namespace ghost::shop {

std::variant<Order, http::Error> parse_order(const http::Request& request) {
  const std::string* key = request.find_header("Idempotency-Key");
  if (key == nullptr) {
    return http::invalid_parameter("Idempotency-Key is required");
  }
  http::JsonBody fields(request.body);
  std::string product_id = fields.required_string("product_id");
  if (std::optional<http::Error> error =
        fields.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  return Order{.idempotency_key = *key, .product_id = std::move(product_id)};
}

std::variant<GrantedPurchase, http::Error> grant_purchase(
  db::Transaction& transaction,
  const Purchase& purchase,
  const sim::Clock& clock
) {
  if (!auth::lock_user(transaction, purchase.user_id)) {
    // 決済を待つ間に、ほかのトランザクションがユーザーを消した
    return auth::unauthorized();
  }
  const sim::Clock::TimePoint now = clock.now();
  const db::Result inserted = transaction.execute(
    "INSERT INTO paid_currency_purchases "
    "(user_id, product_id, granted_paid_gems, purchased_at) "
    "VALUES ($1, $2, $3, $4) RETURNING id",
    {purchase.user_id, purchase.product_id, purchase.paid_gems, now}
  );
  wallet::Balance balance = wallet::read_balance(transaction, purchase.user_id);
  balance.paid_gems += purchase.paid_gems;
  wallet::change_balance(
    transaction, purchase.user_id, {.paid_gems = balance.paid_gems}
  );
  history::add_entry(
    transaction, {.user_id = purchase.user_id,
                  .type = history::EntryType::kPaidCurrencyPurchase,
                  .summary = "商品 " + purchase.product_id + " を購入した",
                  .created_at = now}
  );
  return GrantedPurchase{
    .purchase_id = inserted.rows.at(0).at(0).get<std::int64_t>(),
    .balance = balance
  };
}

}  // namespace ghost::shop
