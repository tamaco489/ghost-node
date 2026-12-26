#include "ghost/item_use/use_item.hpp"

#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/inventory/slots.hpp"
#include "ghost/user/stamina_store.hpp"

namespace ghost::item_use {
namespace {

constexpr std::int64_t kMaxQuantity = 99;

struct Request {
  std::int64_t item_uid;
  std::int32_t quantity;
};

// 404 と 422 も遅延を待ってから返すので、work の失敗ではなく、値として渡す
struct DelayedResult {
  std::variant<UsedItem, http::Error> result;
};

std::variant<Request, http::Error> parse_request(
    const server::Exchange& exchange) {
  const auto item_uid = http::parse_id(exchange.parameters.at("item_uid"));
  if (!item_uid) {
    return http::invalid_id("item_uid");
  }
  http::JsonBody body(exchange.request.body);
  const auto quantity = body.required_integer("quantity", 1, kMaxQuantity);
  if (auto error = body.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  return Request{.item_uid = *item_uid,
                 .quantity = static_cast<std::int32_t>(quantity)};
}

// スタミナの列は 32 ビット。使う前の値は、管理 API で大きくできる
std::int32_t add_stamina(std::int32_t current, std::int32_t recovery,
                         std::int32_t quantity) {
  const std::int64_t sum =
      current + std::int64_t{recovery} * std::int64_t{quantity};
  if (sum > std::numeric_limits<std::int32_t>::max()) {
    throw std::runtime_error("回復したスタミナが、列の範囲を超える");
  }
  return static_cast<std::int32_t>(sum);
}

http::Response to_response(const DelayedResult& delayed) {
  if (const auto* error = std::get_if<http::Error>(&delayed.result)) {
    return http::error_response(*error);
  }
  const auto& used = std::get<UsedItem>(delayed.result);
  return http::json_response(200,
                             {{"item_uid", used.item_uid},
                              {"remaining_quantity", used.remaining_quantity},
                              {"stamina", user::to_json(used.stamina)}});
}

}  // namespace

std::variant<UsedItem, http::Error> use_item(db::Transaction& transaction,
                                             const master::Items& items,
                                             std::int64_t user_id,
                                             std::int64_t item_uid,
                                             std::int32_t quantity,
                                             const sim::Clock& clock) {
  if (!auth::lock_user(transaction, user_id)) {
    throw std::runtime_error("アイテムを使うユーザーが users にいない");
  }
  // ロックを待つ間にも回復するので、ロックのあとに読む
  const auto now = clock.now();

  const auto slot = inventory::find_slot(transaction, user_id, item_uid);
  if (!slot) {
    return inventory::slot_not_found(item_uid);
  }
  const master::Item* item = items.find(slot->item_id);
  if (item == nullptr) {
    throw std::runtime_error("所持品のアイテムが items のマスターにない");
  }
  if (!item->stamina_recovery) {
    return http::Error{
        .status = 422,
        .code = "item_not_usable",
        .message = "item " + std::to_string(item_uid) + " is not a consumable"};
  }
  if (slot->quantity < quantity) {
    return http::Error{.status = 422,
                       .code = "insufficient_quantity",
                       .message = "item " + std::to_string(item_uid) +
                                  " has only " +
                                  std::to_string(slot->quantity)};
  }

  const user::Stamina before =
      user::stamina_at(user::read_stamina(transaction, user_id), now);
  const user::StoredStamina after{
      .current = add_stamina(before.current, *item->stamina_recovery, quantity),
      .updated_at = before.updated_at};
  user::write_stamina(transaction, user_id, after);
  return UsedItem{.item_uid = item_uid,
                  .remaining_quantity =
                      inventory::take_from_slot(transaction, *slot, quantity),
                  .stamina = user::stamina_at(after, now)};
}

server::Handler use_item_handler(const master::Items& items,
                                 const sim::Clock& clock) {
  return [&items, &clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_request(*exchange);
        },
        [&items, &clock](db::Transaction& transaction,
                         const auth::Authenticated& caller,
                         const Request& request)
            -> std::variant<DelayedResult, http::Error> {
          return DelayedResult{use_item(transaction, items, caller.user_id,
                                        request.item_uid, request.quantity,
                                        clock)};
        },
        [exchange](DelayedResult delayed) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [delayed = std::move(delayed)] {
                                return to_response(delayed);
                              }};
        });
  };
}

}  // namespace ghost::item_use
