#include "ghost/quest/finish.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

#include "draw.hpp"
#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/quest/progress.hpp"
#include "request.hpp"

namespace ghost::quest {
namespace {

// 409 も遅延を待ってから返すので、work の失敗ではなく、値として渡す
struct Outcome {
  std::variant<Finished, http::Error> result;
};

http::Response to_response(const Outcome& outcome) {
  if (const auto* error = std::get_if<http::Error>(&outcome.result)) {
    return http::error_response(*error);
  }
  const auto& finished = std::get<Finished>(outcome.result);
  nlohmann::json drops = nlohmann::json::array();
  for (const Drop& drop : finished.drops) {
    drops.push_back({{"item_id", drop.item_id}, {"quantity", drop.quantity}});
  }
  return http::json_response(
      200, {{"quest_id", finished.quest_id}, {"drops", std::move(drops)}});
}

}  // namespace

std::variant<Finished, http::Error> finish_quest(db::Transaction& transaction,
                                                 const master::Items& items,
                                                 std::int64_t user_id,
                                                 const master::Quest& quest,
                                                 const sim::Clock& clock,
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
  // ここより前では引かない。断ったリクエストが、ほかの抽選をずらさないように
  // するため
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
        [&items, &clock, &random](
            db::Transaction& transaction, const auth::Authenticated& caller,
            const master::Quest* quest) -> std::variant<Outcome, http::Error> {
          return Outcome{finish_quest(transaction, items, caller.user_id,
                                      *quest, clock, random)};
        },
        [exchange](Outcome outcome) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [outcome = std::move(outcome)] {
                                return to_response(outcome);
                              }};
        });
  };
}

}  // namespace ghost::quest
