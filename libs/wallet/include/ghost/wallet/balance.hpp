#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>

#include "ghost/db/connection.hpp"

namespace ghost::wallet {

// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。
// 通貨の行がなければ、データが壊れているので、std::runtime_error を投げる。

// ユーザーの通貨の残高。
struct Balance {
  std::int64_t paid_gems;
  std::int64_t free_gems;
  std::int64_t coins;
};

// 応答の本文にする。
[[nodiscard]] nlohmann::json to_json(const Balance& balance);

// 行をロックしない。
// 読んだ値をもとに変えるときは、
// 先に auth::lock_user でユーザーの行をロックする。
[[nodiscard]] Balance read_balance(db::Transaction& transaction,
                                   std::int64_t user_id);

// 残高の置き換え。値のない項目は変えない。値は 0 以上にする。
struct BalanceChange {
  std::optional<std::int64_t> paid_gems = std::nullopt;
  std::optional<std::int64_t> free_gems = std::nullopt;
  std::optional<std::int64_t> coins = std::nullopt;
};

// 変える項目がなければ、SQL を流さない。
// 先に auth::lock_user でユーザーの行をロックしてから呼ぶ。
void change_balance(db::Transaction& transaction, std::int64_t user_id,
                    const BalanceChange& change);

// 残高に足す数。どちらも 0 以上にする。
struct Income {
  std::int64_t free_gems = 0;
  std::int64_t coins = 0;
};

// どちらも 0 なら、SQL を流さない。
// 先に auth::lock_user でユーザーの行をロックしてから呼ぶ。
void add_balance(db::Transaction& transaction, std::int64_t user_id,
                 const Income& income);

}  // namespace ghost::wallet
