#include "ghost/quest/start.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/user/stamina_store.hpp"
#include "request.hpp"

namespace ghost::quest {
namespace {

// 409 と 422 も遅延を待ってから返すので、work の失敗ではなく、値として渡す
struct Outcome {
  std::variant<Started, http::Error> result;
};

http::Response to_response(const Outcome& outcome) {
  if (const auto* error = std::get_if<http::Error>(&outcome.result)) {
    return http::error_response(*error);
  }
  const auto& started = std::get<Started>(outcome.result);
  nlohmann::json body = to_json(started.progress);
  body["stamina"] = user::to_json(started.stamina);
  return http::json_response(200, body);
}

}  // namespace

std::variant<Started, http::Error> start_quest(db::Transaction& transaction,
                                               std::int64_t user_id,
                                               const master::Quest& quest,
                                               const sim::Clock& clock) {
  if (!auth::lock_user(transaction, user_id)) {
    throw std::runtime_error("クエストを始めるユーザーが users にいない");
  }
  // ロックを待つ間にも回復するので、ロックのあとに読む
  const auto now = clock.now();

  if (const auto current = read_progress(transaction, user_id)) {
    return http::Error{.status = 409,
                       .code = "quest_in_progress",
                       .message = "quest " + std::to_string(current->quest_id) +
                                  " is in progress"};
  }
  const user::Stamina before =
      user::stamina_at(user::read_stamina(transaction, user_id), now);
  if (before.current < quest.stamina_cost) {
    return http::Error{.status = 422,
                       .code = "insufficient_stamina",
                       .message = "stamina " + std::to_string(before.current) +
                                  " is less than " +
                                  std::to_string(quest.stamina_cost)};
  }
  const user::StoredStamina after{
      .current = before.current - quest.stamina_cost,
      .updated_at = before.updated_at};
  user::write_stamina(transaction, user_id, after);
  const Progress progress{.quest_id = quest.id, .started_at = now};
  add_progress(transaction, user_id, progress);
  return Started{.progress = progress, .stamina = user::stamina_at(after, now)};
}

server::Handler start_handler(const master::Quests& quests,
                              const sim::Clock& clock) {
  return
      [&quests, &clock](const server::ExchangePtr& exchange) -> server::Step {
        return auth::on_authenticated_worker(
            server::WorkerGroup::kGeneral, exchange, clock,
            [&quests, exchange](const auth::Authenticated& /*caller*/) {
              return find_quest(*exchange, quests);
            },
            [&clock](db::Transaction& transaction,
                     const auth::Authenticated& caller,
                     const master::Quest* quest)
                -> std::variant<Outcome, http::Error> {
              return Outcome{
                  start_quest(transaction, caller.user_id, *quest, clock)};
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
