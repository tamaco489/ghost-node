#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "ghost/db/connection.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::history {

// 履歴の種類。
enum class EntryType : std::uint8_t {
  kGacha,
  kPaidCurrencyPurchase,
  kLimitedItemPurchase,
  kSynthesis,
};

// DB と JSON での名前 (paid_currency_purchase など)。
[[nodiscard]] std::string_view to_text(EntryType type);

// 履歴の 1 件。
struct Entry {
  std::int64_t user_id;
  EntryType type;
  // 日本語の説明。空にしない
  std::string summary;
  sim::Clock::TimePoint created_at;
};

// 履歴を 1 件足す。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
// 空の説明では、db::Error を投げる。
void add_entry(db::Transaction& transaction, const Entry& entry);

}  // namespace ghost::history
