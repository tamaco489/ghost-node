#include "ghost/synthesis/synthesize.hpp"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <nlohmann/json.hpp>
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
#include "ghost/http/json_response.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/wallet/balance.hpp"
#include "rules.hpp"

namespace ghost::synthesis {
namespace {

// 検査を通ったリクエスト。
struct Order {
  const master::Recipe* recipe;
  std::int64_t count;
};

// 遅延を待ったあとの、合成に要るもの。
struct Accepted {
  std::int64_t user_id;
  Order order;
};

std::variant<Order, http::Error> parse_order(const std::string& text,
                                             const master::Recipes& recipes,
                                             Kind kind) {
  auto parsed = parse_request(text, kind);
  if (auto* error = std::get_if<http::Error>(&parsed)) {
    return std::move(*error);
  }
  const auto& request = std::get<Request>(parsed);
  const master::Recipe* recipe = recipes.find(request.recipe_id);
  if (recipe == nullptr) {
    return http::Error{
        .status = 404,
        .code = "recipe_not_found",
        .message =
            "recipe " + std::to_string(request.recipe_id) + " was not found"};
  }
  return Order{.recipe = recipe, .count = request.count};
}

std::string make_summary(const master::Recipe& recipe, bool success) {
  return "レシピ " + std::to_string(recipe.id) + " の合成に" +
         (success ? "成功" : "失敗") + "した";
}

// 合成した結果。
struct Synthesized {
  // 成功した回の分だけ、回の順に並べる。それぞれ、付与した直後の枠の状態
  std::vector<inventory::Slot> items;
  // item_id の昇順
  std::vector<Consumed> consumed;
  // 消費したあとのコイン
  std::int64_t coins;
};

// user_id のユーザーの素材とコインを使い、recipe の合成を count 回行う。
// 回ごとに成功を抽選し、成功したらアイテムを 1 個付与する。
// どちらでも、履歴を 1 行書く。失敗しても、素材とコインは戻さない。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
//
// 素材は、全回分を先に、古い枠から減らす。
// 付与でアイテムの max_stack を超える分は切り捨てる。
// そのときも成功とし、今の枠の状態を返す。
//
// 先にユーザーの行をロックし、トランザクションが終わるまで持つ。
// clock は、ロックを取ったあとに 1 回だけ読む。
//
// 次のときは、何も変えず、乱数も引かずに Error を返す。上から順に確かめる。
// - ユーザーがいない: 401 の unauthorized
// - 全回分の素材が足りない: 422 の insufficient_materials
// - 全回分のコインが足りない: 422 の insufficient_coins
//
// count は 1 以上にする。
// できるアイテムがマスターになければ std::runtime_error を投げる。
[[nodiscard]] std::variant<Synthesized, http::Error> synthesize(
    db::Transaction& transaction, const master::Items& items,
    std::int64_t user_id, const master::Recipe& recipe, std::int64_t count,
    const sim::Clock& clock, sim::Random& random) {
  if (!auth::lock_user(transaction, user_id)) {
    return auth::unauthorized();
  }
  const auto now = clock.now();
  const master::Item* output = items.find(recipe.output_item_id);
  if (output == nullptr) {
    throw std::runtime_error("レシピのできるアイテムが items のマスターにない");
  }

  std::vector<std::vector<inventory::Slot>> slots;
  slots.reserve(recipe.materials.size());
  Owned owned{.materials = {},
              .coins = wallet::read_balance(transaction, user_id).coins};
  for (const master::RecipeMaterial& material : recipe.materials) {
    slots.push_back(
        inventory::read_oldest_slots(transaction, user_id, material.item_id));
    owned.materials.push_back(inventory::total_quantity(slots.back()));
  }
  if (auto error = find_shortage(recipe, count, owned)) {
    return *std::move(error);
  }

  Synthesized synthesized{.items = {},
                          .consumed = {},
                          .coins = owned.coins - recipe.coins_cost * count};
  for (std::size_t i = 0; i < recipe.materials.size(); ++i) {
    const auto& [item_id, quantity] = recipe.materials.at(i);
    const std::int64_t total = quantity * count;
    inventory::take_from_slots(transaction, slots.at(i), total);
    synthesized.consumed.push_back({.item_id = item_id, .quantity = total});
  }
  if (recipe.coins_cost > 0) {
    wallet::change_balance(transaction, user_id, {.coins = synthesized.coins});
  }
  for (std::int64_t i = 0; i < count; ++i) {
    const bool success = draw_success(recipe, random);
    if (success) {
      synthesized.items.push_back(inventory::grant_item(transaction, user_id,
                                                        recipe.output_item_id,
                                                        *output, 1, now)
                                      .slots.at(0));
    }
    history::add_entry(transaction, {.user_id = user_id,
                                     .type = "synthesis",
                                     .summary = make_summary(recipe, success),
                                     .created_at = now});
  }
  return synthesized;
}

// 単発と一括の本文に共通の、recipe_id、consumed、coins を作る。
nlohmann::json make_common_body(const Synthesized& synthesized,
                                const Order& order) {
  nlohmann::json consumed = nlohmann::json::array();
  for (const Consumed& material : synthesized.consumed) {
    consumed.push_back(
        {{"item_id", material.item_id}, {"quantity", material.quantity}});
  }
  return {{"recipe_id", order.recipe->id},
          {"consumed", std::move(consumed)},
          {"coins", synthesized.coins}};
}

http::Response to_single_response(const Synthesized& synthesized,
                                  const Order& order) {
  nlohmann::json body = make_common_body(synthesized, order);
  const bool success = !synthesized.items.empty();
  body["success"] = success;
  body["item"] =
      success ? inventory::to_json(synthesized.items.at(0)) : nlohmann::json();
  return http::json_response(200, body);
}

http::Response to_bulk_response(const Synthesized& synthesized,
                                const Order& order) {
  nlohmann::json body = make_common_body(synthesized, order);
  nlohmann::json items = nlohmann::json::array();
  for (const inventory::Slot& slot : synthesized.items) {
    items.push_back(inventory::to_json(slot));
  }
  const auto success_count = std::ssize(synthesized.items);
  body["success_count"] = success_count;
  body["failure_count"] = order.count - success_count;
  body["items"] = std::move(items);
  return http::json_response(200, body);
}

server::Handler make_handler(const master::Recipes& recipes,
                             const master::Items& items,
                             const sim::Clock& clock, sim::Random& random,
                             Kind kind) {
  return [&recipes, &items, &clock, &random,
          kind](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange, &recipes, kind](const auth::Authenticated& /*caller*/) {
          return parse_order(exchange->request.body, recipes, kind);
        },
        // 合成は、遅延を待ったあとに、別のトランザクションで行う
        [](db::Transaction& /*transaction*/, const auth::Authenticated& caller,
           const Order& order) -> std::variant<Accepted, http::Error> {
          return Accepted{.user_id = caller.user_id, .order = order};
        },
        [exchange, &items, &clock, &random, kind](const Accepted& accepted) {
          return server::Wait{
              .delay = kind == Kind::kBulk
                           ? exchange->take_delay(accepted.order.count)
                           : exchange->take_delay(),
              .next = [&items, &clock, &random, kind,
                       accepted]() -> server::Step {
                return server::on_worker(
                    server::WorkerGroup::kGeneral,
                    [&items, &clock, &random,
                     accepted](db::Connection& connection) {
                      const auto& [user_id, order] = accepted;
                      const auto transaction = connection.begin();
                      auto result =
                          synthesize(*transaction, items, user_id,
                                     *order.recipe, order.count, clock, random);
                      if (std::holds_alternative<Synthesized>(result)) {
                        transaction->commit();
                      }
                      return result;
                    },
                    [order = accepted.order,
                     kind](const std::variant<Synthesized, http::Error>& result)
                        -> server::Step {
                      if (const auto* error =
                              std::get_if<http::Error>(&result)) {
                        return http::error_response(*error);
                      }
                      const auto& synthesized = std::get<Synthesized>(result);
                      if (kind == Kind::kSingle) {
                        return to_single_response(synthesized, order);
                      }
                      return to_bulk_response(synthesized, order);
                    });
              }};
        });
  };
}

}  // namespace

server::Handler synthesis_handler(const master::Recipes& recipes,
                                  const master::Items& items,
                                  const sim::Clock& clock,
                                  sim::Random& random) {
  return make_handler(recipes, items, clock, random, Kind::kSingle);
}

server::Handler bulk_synthesis_handler(const master::Recipes& recipes,
                                       const master::Items& items,
                                       const sim::Clock& clock,
                                       sim::Random& random) {
  return make_handler(recipes, items, clock, random, Kind::kBulk);
}

}  // namespace ghost::synthesis
