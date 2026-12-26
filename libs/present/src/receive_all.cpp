#include "ghost/present/receive_all.hpp"

#include <cstdint>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/array_text.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/master/items.hpp"
#include "ghost/present/presents.hpp"
#include "ghost/present/reward.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/wallet/balance.hpp"
#include "present_row.hpp"

namespace ghost::present {
namespace {

// 1 回で受け取る件数の上限。
constexpr std::int64_t kMaxReceived = 100;

// 受け取った結果。
struct Received {
  std::int64_t received_count;
  // まだ受け取っていない件数。期限が切れたものは数えない
  std::int64_t remaining_count;
  // 実際に加えた数を、種類とアイテムごとに合計したもの。
  // 1 つも加えなかったものは入れない。
  // coins、free_gems、item (item_id の昇順) の順に並べる
  std::vector<Reward> rewards;
};

// 遅延を待つ前に読んだもの。
struct Waiting {
  std::int64_t user_id;
  // 受け取れる件数。kMaxReceived で打ち切る
  std::int64_t count;
};

std::variant<Waiting, http::Error> count_receivable(
    db::Transaction& transaction, const auth::Authenticated& caller) {
  const db::Result result = transaction.execute(
      "SELECT count(*) FROM (SELECT 1 FROM presents WHERE user_id = $1 "
      "AND received_at IS NULL AND (expires_at IS NULL OR expires_at > $2) "
      "LIMIT $3) AS receivable",
      {caller.user_id, caller.now, kMaxReceived});
  return Waiting{.user_id = caller.user_id,
                 .count = result.rows.at(0).at(0).get<std::int64_t>()};
}

// 種類とアイテムごとの合計。
struct Totals {
  wallet::Income income;
  std::map<std::int64_t, std::int64_t> items;
};

Totals sum(const std::vector<Present>& presents) {
  Totals totals;
  for (const Present& present : presents) {
    const auto& [type, item_id, quantity] = present.reward;
    switch (type) {
      case RewardType::kItem:
        if (!item_id) {
          throw std::logic_error("アイテムのプレゼントに item_id がない");
        }
        totals.items[*item_id] += quantity;
        break;
      case RewardType::kFreeGems:
        totals.income.free_gems += quantity;
        break;
      case RewardType::kCoins:
        totals.income.coins += quantity;
        break;
    }
  }
  return totals;
}

// 所持品と通貨に加え、実際に加えたものを返す。
std::vector<Reward> give(db::Transaction& transaction,
                         const master::Items& items, std::int64_t user_id,
                         const Totals& totals, sim::Clock::TimePoint now) {
  std::vector<Reward> rewards;
  if (totals.income.coins > 0) {
    rewards.push_back({.type = RewardType::kCoins,
                       .item_id = std::nullopt,
                       .quantity = totals.income.coins});
  }
  if (totals.income.free_gems > 0) {
    rewards.push_back({.type = RewardType::kFreeGems,
                       .item_id = std::nullopt,
                       .quantity = totals.income.free_gems});
  }
  wallet::add_balance(transaction, user_id, totals.income);
  for (const auto& [item_id, quantity] : totals.items) {
    const master::Item* item = items.find(item_id);
    if (item == nullptr) {
      throw std::runtime_error("プレゼントのアイテムが items のマスターにない");
    }
    // 合計してから上限で切っても、1 件ずつ加えたときと同じ数になる
    const auto added = inventory::grant_item(transaction, user_id, item_id,
                                             *item, quantity, now)
                           .added;
    if (added > 0) {
      rewards.push_back(
          {.type = RewardType::kItem, .item_id = item_id, .quantity = added});
    }
  }
  return rewards;
}

void mark_received(db::Transaction& transaction,
                   const std::vector<Present>& presents,
                   sim::Clock::TimePoint now) {
  std::vector<std::int64_t> ids;
  ids.reserve(presents.size());
  for (const Present& present : presents) {
    ids.push_back(present.id);
  }
  const db::Result updated = transaction.execute(
      "UPDATE presents SET received_at = $2 "
      "WHERE id = ANY($1::bigint[]) AND received_at IS NULL",
      {db::to_array_text(ids), now});
  if (std::cmp_not_equal(updated.affected_rows, ids.size())) {
    throw std::runtime_error("ロックの中で読んだプレゼントがない");
  }
}

http::Response to_response(const Received& received) {
  nlohmann::json rewards = nlohmann::json::array();
  for (const Reward& reward : received.rewards) {
    rewards.push_back(to_json(reward));
  }
  return http::json_response(200,
                             {{"received_count", received.received_count},
                              {"remaining_count", received.remaining_count},
                              {"rewards", std::move(rewards)}});
}

// user_id のユーザーの、受け取っていないプレゼントを受け取る。
// 古い順 (created_at、id の昇順) に、kMaxReceived 件まで受け取る。
// 受け取ったものは、所持品と通貨に加える。
// 期限が切れたものは受け取らない。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// アイテムの max_stack を超える分は切り捨て、プレゼントは受け取り済みにする。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。
// ユーザーがいなければ auth::unauthorized() を返す。
// clock は、ロックを取ったあとに 1 回だけ読む。
// アイテムがマスターになければ std::runtime_error を投げる。
std::variant<Received, http::Error> receive_all(db::Transaction& transaction,
                                                const master::Items& items,
                                                std::int64_t user_id,
                                                const sim::Clock& clock) {
  if (!auth::lock_user(transaction, user_id)) {
    return auth::unauthorized();
  }
  // ロックを待つ間にも期限が切れるので、ロックのあとに読む
  const auto now = clock.now();
  const db::Result rows = transaction.execute(
      "SELECT id, reward_type, item_id, quantity, message, created_at, "
      "expires_at FROM presents WHERE user_id = $1 "
      "AND received_at IS NULL AND (expires_at IS NULL OR expires_at > $2) "
      "ORDER BY created_at, id LIMIT $3",
      {user_id, now, kMaxReceived});
  std::vector<Present> presents;
  presents.reserve(rows.rows.size());
  for (const db::Row& row : rows.rows) {
    presents.push_back(to_present(row));
  }
  Received received{.received_count = std::ssize(presents),
                    .remaining_count = 0,
                    .rewards = {}};
  if (!presents.empty()) {
    received.rewards = give(transaction, items, user_id, sum(presents), now);
    mark_received(transaction, presents, now);
  }
  received.remaining_count = count_unexpired(transaction, user_id, now);
  return received;
}

}  // namespace

server::Handler receive_all_handler(const master::Items& items,
                                    const sim::Clock& clock) {
  return [&items, &clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock, count_receivable,
        [&items, &clock, exchange](const Waiting& waiting) {
          return server::Wait{
              .delay = exchange->take_delay(waiting.count),
              .next = [&items, &clock,
                       user_id = waiting.user_id]() -> server::Step {
                return server::on_worker(
                    server::WorkerGroup::kGeneral,
                    [&items, &clock, user_id](db::Connection& connection) {
                      const auto transaction = connection.begin();
                      auto result =
                          receive_all(*transaction, items, user_id, clock);
                      if (std::holds_alternative<Received>(result)) {
                        transaction->commit();
                      }
                      return result;
                    },
                    [](const std::variant<Received, http::Error>& result)
                        -> server::Step {
                      // 待つ間に、ユーザーが消されることがある。
                      // ほかのトランザクションが消すと、エラーになる
                      if (const auto* error =
                              std::get_if<http::Error>(&result)) {
                        return http::error_response(*error);
                      }
                      return to_response(std::get<Received>(result));
                    });
              }};
        });
  };
}

}  // namespace ghost::present
