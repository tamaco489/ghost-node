#include "ghost/gacha/draw.hpp"

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/history/history_entry.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/idempotency/idempotency.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/master/gachas.hpp"
#include "ghost/master/items.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/random.hpp"
#include "ghost/wallet/balance.hpp"
#include "rules.hpp"

namespace ghost::gacha {
namespace {

struct Request {
  std::int64_t gacha_id;
  std::int64_t count;
  // Idempotency-Key の値。形は、登録するときに確かめる
  std::optional<std::string> key;
};

// 遅延を待ってから引くもの。
struct Accepted {
  std::int64_t user_id;
  const master::Gacha* gacha;
  std::int64_t count;
  // Idempotency-Key がなければ、値もない
  std::optional<idempotency::Attempt> attempt;
};

// これから引くか、同じリクエストの前回の応答。
using Decision = std::variant<Accepted, http::Response>;

using Outcome = std::variant<http::Response, http::Error>;

struct DrawnItem {
  // 付与したあとの、所持品の枠
  inventory::Slot slot;
  // 1〜5
  std::int32_t rarity;
};

// 引いた結果。
struct Drawn {
  std::int64_t gacha_id;
  // 引いた順
  std::vector<DrawnItem> items;
  // 引いたあとの残高
  wallet::Balance balance;
};

std::variant<Request, http::Error> parse_request(
    const server::Exchange& exchange) {
  const auto gacha_id = http::parse_id(exchange.parameters.at("gacha_id"));
  if (!gacha_id) {
    return http::invalid_id("gacha_id");
  }
  http::JsonBody body(exchange.request.body);
  const auto count = body.required_integer("count", 1, 10);
  if (auto error = body.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  if (count != 1 && count != 10) {
    return http::invalid_parameter("count must be 1 or 10");
  }
  Request request{.gacha_id = *gacha_id, .count = count, .key = std::nullopt};
  if (const auto* key = exchange.request.find_header("Idempotency-Key")) {
    request.key = *key;
  }
  return request;
}

std::variant<Decision, http::Error> accept(db::Transaction& transaction,
                                           const server::Exchange& exchange,
                                           const master::Gachas& gachas,
                                           const auth::Authenticated& caller,
                                           const Request& request) {
  std::optional<idempotency::Attempt> attempt;
  if (request.key) {
    auto registered = idempotency::register_key(
        transaction, caller.user_id, *request.key, exchange, caller.now);
    if (auto* error = std::get_if<http::Error>(&registered)) {
      return std::move(*error);
    }
    auto& registration = std::get<idempotency::Registration>(registered);
    if (auto* previous = std::get_if<http::Response>(&registration)) {
      return Decision(std::move(*previous));
    }
    attempt = std::get<idempotency::Attempt>(std::move(registration));
  }
  // キーの登録と同じトランザクションの中で確かめる。
  // Error を返すと登録も取り消されるので、キーを消さなくてよい
  const master::Gacha* gacha = gachas.find(request.gacha_id);
  if (gacha == nullptr || !is_open(*gacha, caller.now)) {
    return http::Error{.status = 404,
                       .code = "gacha_not_found",
                       .message = "gacha " + std::to_string(request.gacha_id) +
                                  " was not found or is not open"};
  }
  return Decision(Accepted{.user_id = caller.user_id,
                           .gacha = gacha,
                           .count = request.count,
                           .attempt = std::move(attempt)});
}

http::Response to_response(const Drawn& drawn) {
  nlohmann::json items = nlohmann::json::array();
  for (const DrawnItem& drawn_item : drawn.items) {
    items.push_back({{"item_id", drawn_item.slot.item_id},
                     {"rarity", drawn_item.rarity},
                     {"item_uid", drawn_item.slot.item_uid}});
  }
  return http::json_response(200, {{"gacha_id", drawn.gacha_id},
                                   {"items", std::move(items)},
                                   {"wallet", wallet::to_json(drawn.balance)}});
}

// work を 1 つのトランザクションで行い、確定する。
// キーがあれば、応答も保存する。
Outcome run(db::Connection& connection,
            const std::optional<idempotency::Attempt>& attempt,
            const idempotency::Work& work) {
  if (attempt) {
    return idempotency::run_registered(connection, *attempt, work);
  }
  const auto transaction = connection.begin();
  Outcome outcome = work(*transaction);
  if (!std::holds_alternative<http::Error>(outcome)) {
    transaction->commit();
  }
  return outcome;
}

// user_id のユーザーのジェムを使って、gacha を count 回引く。
// 出たアイテムの付与と、履歴の書き込みまで行う。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
// count は 1 か 10 にする。
//
// ジェムは無償のものから使い、足りない分だけ有償のものを使う。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。
// clock は、ロックを取ったあとに 1 回だけ読み、付与と履歴の日時にする。
// 開催期間は確かめないので、呼ぶ側が先に確かめる。
// random は、ジェムが足りるときだけ、列 sim::kDrawStream から count 回引く。
//
// 次のときは、何も変えずに Error を返す。上から順に確かめる。
// - ユーザーがいない: 401 の unauthorized
// - ジェムが足りない: 422 の insufficient_gems
//
// 出たアイテムがマスターになければ std::runtime_error を投げる。
[[nodiscard]] std::variant<Drawn, http::Error> draw(
    db::Transaction& transaction, std::int64_t user_id,
    const master::Gacha& gacha, std::int64_t count, const master::Items& items,
    const sim::Clock& clock, sim::Random& random) {
  if (!auth::lock_user(transaction, user_id)) {
    return auth::unauthorized();
  }
  const auto now = clock.now();

  const std::int64_t price = count == 1 ? gacha.price_single : gacha.price_ten;
  const auto balance =
      pay_gems(wallet::read_balance(transaction, user_id), price);
  if (!balance) {
    return http::Error{.status = 422,
                       .code = "insufficient_gems",
                       .message = std::to_string(price) + " gems are required"};
  }
  wallet::change_balance(
      transaction, user_id,
      {.paid_gems = balance->paid_gems, .free_gems = balance->free_gems});

  Drawn drawn{.gacha_id = gacha.id, .items = {}, .balance = *balance};
  drawn.items.reserve(static_cast<std::size_t>(count));
  for (std::int64_t i = 0; i < count; ++i) {
    const std::int64_t item_id =
        pick_item(gacha, random.uniform(sim::kDrawStream, 0,
                                        master::kGachaProbabilityTotal - 1));
    const master::Item* item = items.find(item_id);
    if (item == nullptr) {
      throw std::runtime_error("ガチャのアイテムが items のマスターにない");
    }
    const auto granted =
        inventory::grant_item(transaction, user_id, item_id, *item, 1, now);
    drawn.items.push_back(
        {.slot = granted.slots.at(0), .rarity = item->rarity});
  }
  history::add_entry(transaction,
                     {.user_id = user_id,
                      .type = "gacha",
                      .summary = "ガチャ " + std::to_string(gacha.id) + " を " +
                                 std::to_string(count) + " 回引いた",
                      .created_at = now});
  return drawn;
}

}  // namespace

server::Handler draw_handler(const master::Gachas& gachas,
                             const master::Items& items,
                             const sim::Clock& clock, sim::Random& random) {
  return [&gachas, &items, &clock,
          &random](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_precheck(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_request(*exchange);
        },
        [exchange, &gachas](db::Transaction& transaction,
                            const auth::Authenticated& caller,
                            const Request& request) {
          return accept(transaction, *exchange, gachas, caller, request);
        },
        [exchange, &items, &clock, &random](Decision decision) -> server::Step {
          if (auto* previous = std::get_if<http::Response>(&decision)) {
            return std::move(*previous);
          }
          const auto fault = exchange->take_database_fault();
          auto delay = fault.delay;
          // DB の失敗では、障害の遅延だけを待つ
          if (fault.result == sim::CallResult::kSuccess) {
            delay += exchange->take_delay();
          }
          return server::Wait{
              .delay = delay,
              .next = [fault, &items, &clock, &random,
                       accepted = std::get<Accepted>(
                           std::move(decision))]() -> server::Step {
                return server::on_worker(
                    server::WorkerGroup::kGeneral,
                    [fault, &items, &clock, &random,
                     accepted](db::Connection& connection) {
                      return run(
                          connection, accepted.attempt,
                          [&](db::Transaction& transaction) -> Outcome {
                            if (fault.result != sim::CallResult::kSuccess) {
                              return http::internal_error();
                            }
                            auto result = draw(transaction, accepted.user_id,
                                               *accepted.gacha, accepted.count,
                                               items, clock, random);
                            if (auto* error =
                                    std::get_if<http::Error>(&result)) {
                              return std::move(*error);
                            }
                            return to_response(std::get<Drawn>(result));
                          });
                    },
                    [](Outcome outcome) -> server::Step {
                      if (const auto* error =
                              std::get_if<http::Error>(&outcome)) {
                        return http::error_response(*error);
                      }
                      return std::get<http::Response>(std::move(outcome));
                    });
              }};
        });
  };
}

}  // namespace ghost::gacha
