#include "ghost/login_bonus/receive.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/login_bonus/state.hpp"
#include "ghost/master/login_bonus_rewards.hpp"
#include "ghost/present/presents.hpp"
#include "ghost/present/reward.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::login_bonus {
namespace {

constexpr std::chrono::days kPresentLifetime{30};

// 受け取った結果。
struct Received {
  // 受け取ったあとの連続日数。1 以上
  std::int32_t consecutive_days;
  // プレゼントに入れた報酬。その日の分を受け取り済みなら nullopt
  std::optional<present::Reward> reward;
};

// 遅延を待つ前に読んだもの。
struct Waiting {
  std::int64_t user_id;
  // 今日の分を、まだ受け取っていないか
  bool receivable;
};

std::variant<Waiting, http::Error> check_receivable(
    db::Transaction& transaction, const auth::Authenticated& caller) {
  const State state = read_state(transaction, caller.user_id);
  const auto next = next_consecutive_days(state, sim::japan_date(caller.now));
  return Waiting{.user_id = caller.user_id, .receivable = next.has_value()};
}

// 連続日数が consecutive_days 日目の報酬。1 以上を渡す。
present::Reward reward_on(const master::LoginBonusRewards& rewards,
                          std::int32_t consecutive_days) {
  const std::size_t index = (static_cast<std::size_t>(consecutive_days) - 1) %
                            master::kLoginBonusCycleDays;
  const master::LoginBonusReward& reward = rewards.rewards().at(index);
  const auto type = present::parse_reward_type(reward.type);
  if (!type) {
    // 表の制約で入らない
    throw std::runtime_error("ログインボーナスの報酬の種類が分からない");
  }
  return {
      .type = *type, .item_id = reward.item_id, .quantity = reward.quantity};
}

http::Response to_response(const Received& received) {
  nlohmann::json rewards = nlohmann::json::array();
  if (received.reward) {
    rewards.push_back(present::to_json(*received.reward));
  }
  return http::json_response(200,
                             {{"received", received.reward.has_value()},
                              {"consecutive_days", received.consecutive_days},
                              {"rewards", std::move(rewards)}});
}

// user_id のユーザーに、今日 (日本時間) の報酬を渡す。
// 報酬は、期限が 30 日のプレゼントにする。
// 受け取り済みなら、何も変えない。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。
// ユーザーがいなければ auth::unauthorized() を返す。
// clock は、ロックを取ったあとに 1 回だけ読む。
std::variant<Received, http::Error> receive(
    db::Transaction& transaction, const master::LoginBonusRewards& rewards,
    std::int64_t user_id, const sim::Clock& clock) {
  if (!auth::lock_user(transaction, user_id)) {
    return auth::unauthorized();
  }
  // ロックを待つ間にも日付が変わるので、ロックのあとに読む
  const auto now = clock.now();
  const std::chrono::sys_days today = sim::japan_date(now);
  const State state = read_state(transaction, user_id);
  const auto next = next_consecutive_days(state, today);
  if (!next) {
    return Received{.consecutive_days = state.consecutive_days,
                    .reward = std::nullopt};
  }
  const present::Reward reward = reward_on(rewards, *next);
  write_state(transaction, user_id,
              {.last_date = today, .consecutive_days = *next});
  present::add_present(
      transaction, user_id,
      {.reward = reward,
       .message = "ログインボーナス " + std::to_string(*next) + " 日目",
       .created_at = std::nullopt,
       .expires_at = now + kPresentLifetime},
      now);
  return Received{.consecutive_days = *next, .reward = reward};
}

}  // namespace

server::Handler receive_handler(const master::LoginBonusRewards& rewards,
                                const sim::Clock& clock) {
  return [&rewards,
          &clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock, check_receivable,
        [&rewards, &clock, exchange](const Waiting& waiting) {
          return server::Wait{
              .delay = waiting.receivable ? exchange->take_delay()
                                          : std::chrono::milliseconds{0},
              .next = [&rewards, &clock,
                       user_id = waiting.user_id]() -> server::Step {
                return server::on_worker(
                    server::WorkerGroup::kGeneral,
                    [&rewards, &clock, user_id](db::Connection& connection) {
                      const auto transaction = connection.begin();
                      auto result =
                          receive(*transaction, rewards, user_id, clock);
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

}  // namespace ghost::login_bonus
