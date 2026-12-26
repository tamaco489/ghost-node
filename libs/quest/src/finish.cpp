#include "ghost/quest/finish.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "draw.hpp"
#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/inventory/slots.hpp"
#include "progress_change.hpp"
#include "request.hpp"

namespace ghost::quest {
namespace {

// 所持品に加えた素材と数。
struct Drop {
  std::int64_t item_id;
  std::int64_t quantity;
};

// クエストを終えた結果。
struct Finished {
  std::int64_t quest_id;
  // max_stack を超えて切り捨てた分は除く。1 つも加えなかったものは入れない
  std::vector<Drop> drops;
};

// 409 も遅延を待ってから返すので、work の失敗ではなく、値として渡す
struct DelayedResult {
  std::variant<Finished, http::Error> result;
};

http::Response to_response(const DelayedResult& delayed) {
  if (const auto* error = std::get_if<http::Error>(&delayed.result)) {
    return http::error_response(*error);
  }
  const auto& finished = std::get<Finished>(delayed.result);
  nlohmann::json drops = nlohmann::json::array();
  for (const Drop& drop : finished.drops) {
    drops.push_back({{"item_id", drop.item_id}, {"quantity", drop.quantity}});
  }
  return http::json_response(
      200, {{"quest_id", finished.quest_id}, {"drops", std::move(drops)}});
}

// user_id のユーザーの進行中の quest を消し、抽選した素材を所持品に加える。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
// 履歴には書かない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。
// clock は、ロックを取ったあとに 1 回だけ読む。
//
// quest が進行中でなければ (別のクエストが進行中のときを含む)、
// 何も変えずに 409 の quest_not_started を返す。
//
// 抽選は、進行中のクエストを消せたあとに、すべての候補の分をまとめて引く。
// 断ったリクエストと、そこまでに失敗したリクエストは、乱数を引かない。
// なので、やり直しても、同じシードなら、失敗がなかったときと同じ結果になる。
// 引いたあとの付与か確定で失敗したときは、乱数の列を戻さない。
// やり直すと列の続きを引く。
// 引く回数は当たり外れで変わらない。
// そのため、1 件ずつ終えるなら、この場合も、
// 結果はシードと抽選した順番だけで決まる。
//
// 同時に終えると、1 件の分の途中にほかの分が混ざることがある。
// どの分がどの結果になるかだけでなく、素材の合計も変わりうる。
//
// ユーザーがいないか、
// 素材がアイテムのマスターになければ std::runtime_error を投げる。
[[nodiscard]] std::variant<Finished, http::Error> finish_quest(
    db::Transaction& transaction, const master::Items& items,
    std::int64_t user_id, const master::Quest& quest, const sim::Clock& clock,
    sim::Random& random) {
  if (!auth::lock_user(transaction, user_id)) {
    throw std::runtime_error("クエストを終えるユーザーが users にいない");
  }
  const auto now = clock.now();
  if (!remove_progress(transaction, user_id, quest.id)) {
    return http::Error{.status = 409,
                       .code = "quest_not_started",
                       .message = "quest " + std::to_string(quest.id) +
                                  " has not been started"};
  }
  // ここより前では引かない。
  // 断ったリクエストが、ほかの抽選をずらさないようにするため
  const std::vector<DrawnItem> drawn = draw_items(random, quest.drops);
  Finished finished{.quest_id = quest.id, .drops = {}};
  finished.drops.reserve(drawn.size());
  for (const auto& [item_id, quantity] : drawn) {
    const master::Item* item = items.find(item_id);
    if (item == nullptr) {
      throw std::runtime_error("クエストの素材が items のマスターにない");
    }
    const auto added = inventory::grant_item(transaction, user_id, item_id,
                                             *item, quantity, now)
                           .added;
    if (added > 0) {
      finished.drops.push_back({.item_id = item_id, .quantity = added});
    }
  }
  return finished;
}

}  // namespace

server::Handler finish_handler(const master::Quests& quests,
                               const master::Items& items,
                               const sim::Clock& clock, sim::Random& random) {
  return [&quests, &items, &clock,
          &random](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [&quests, exchange](const auth::Authenticated& /*caller*/) {
          return find_quest(*exchange, quests);
        },
        [&items, &clock, &random](db::Transaction& transaction,
                                  const auth::Authenticated& caller,
                                  const master::Quest* quest)
            -> std::variant<DelayedResult, http::Error> {
          return DelayedResult{finish_quest(transaction, items, caller.user_id,
                                            *quest, clock, random)};
        },
        [exchange](DelayedResult delayed) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [delayed = std::move(delayed)] {
                                return to_response(delayed);
                              }};
        });
  };
}

}  // namespace ghost::quest
