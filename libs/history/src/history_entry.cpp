#include "ghost/history/history_entry.hpp"

#include <stdexcept>
#include <string>

namespace ghost::history {

std::string_view to_text(EntryType type) {
  switch (type) {
    case EntryType::kGacha:
      return "gacha";
    case EntryType::kPaidCurrencyPurchase:
      return "paid_currency_purchase";
    case EntryType::kLimitedItemPurchase:
      return "limited_item_purchase";
    case EntryType::kSynthesis:
      return "synthesis";
  }
  throw std::logic_error("知らない履歴の種類");
}

void add_entry(db::Transaction& transaction, const Entry& entry) {
  transaction.execute(
      "INSERT INTO histories (user_id, type, summary, created_at) "
      "VALUES ($1, $2, $3, $4)",
      {entry.user_id, to_text(entry.type), entry.summary, entry.created_at});
}

}  // namespace ghost::history
