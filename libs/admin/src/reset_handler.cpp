#include "ghost/admin/reset_handler.hpp"

#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/friend/friend_request.hpp"
#include "ghost/guild/guild.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/idempotency/idempotency.hpp"
#include "ghost/limited_item/stock.hpp"
#include "ghost/raid/raid.hpp"
#include "ghost/ranking/scores.hpp"
#include "ghost/room/room.hpp"
#include "ghost/shop/receipt.hpp"

namespace ghost::admin {
namespace {

struct Targets {
  bool limited_items = false;
  bool guilds = false;
  bool friend_requests = false;
  bool raids = false;
  bool rankings = false;
  bool rooms = false;
  bool receipts = false;
  bool idempotency = false;
  bool clock = false;
  bool random = false;
  bool latency = false;
  bool faults = false;
};

std::variant<Targets, http::Error> parse_targets(const std::string& text) {
  http::JsonBody body(text.empty() ? "{}" : text);
  const auto names = body.optional_strings("targets");
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  if (!names) {
    return Targets{.limited_items = true,
                   .guilds = true,
                   .friend_requests = true,
                   .raids = true,
                   .rankings = true,
                   .rooms = true,
                   .receipts = true,
                   .idempotency = true,
                   .clock = true,
                   .random = true,
                   .latency = true,
                   .faults = true};
  }
  Targets targets;
  for (const std::string& name : *names) {
    if (name == "limited_items") {
      targets.limited_items = true;
    } else if (name == "guilds") {
      targets.guilds = true;
    } else if (name == "friend_requests") {
      targets.friend_requests = true;
    } else if (name == "raids") {
      targets.raids = true;
    } else if (name == "rankings") {
      targets.rankings = true;
    } else if (name == "rooms") {
      targets.rooms = true;
    } else if (name == "receipts") {
      targets.receipts = true;
    } else if (name == "idempotency") {
      targets.idempotency = true;
    } else if (name == "clock") {
      targets.clock = true;
    } else if (name == "random") {
      targets.random = true;
    } else if (name == "latency") {
      targets.latency = true;
    } else if (name == "faults") {
      targets.faults = true;
    } else {
      return http::invalid_parameter(
          R"(targets must contain only "limited_items", "guilds", )"
          R"("friend_requests", "raids", "rankings", "rooms", "receipts", )"
          R"("idempotency", )"
          R"("clock", "random", "latency", and "faults")");
    }
  }
  return targets;
}

}  // namespace

server::Handler reset_handler(sim::AdjustableClock& clock, sim::Random& random,
                              sim::Injection& injection,
                              ranking::TopCache& ranking_cache) {
  return [&clock, &random, &injection,
          &ranking_cache](const server::ExchangePtr& exchange) -> server::Step {
    const auto parsed = parse_targets(exchange->request.body);
    if (const auto* error = std::get_if<http::Error>(&parsed)) {
      return http::error_response(*error);
    }
    const auto targets = std::get<Targets>(parsed);
    // 時刻を変えるので、ループのスレッドで呼ぶ (clock_handler)
    const auto restore_settings = [&clock, &random, &injection, &ranking_cache,
                                   targets] {
      // 確定する前に消すと、消したあとに、戻す前のスコアを集計し直しうる
      if (targets.rankings) {
        ranking_cache.clear();
      }
      if (targets.clock) {
        clock.use_real();
      }
      if (targets.random) {
        random.reseed(sim::Random::kDefaultSeed);
      }
      if (targets.latency) {
        injection.restore_endpoints();
      }
      if (targets.faults) {
        injection.restore_targets();
      }
      return http::Response{.status = 204};
    };
    if (!targets.limited_items && !targets.guilds && !targets.friend_requests &&
        !targets.raids && !targets.rankings && !targets.rooms &&
        !targets.receipts && !targets.idempotency) {
      return restore_settings();
    }
    return server::on_worker(
        server::WorkerGroup::kAdmin,
        [targets](db::Connection& connection) {
          const auto transaction = connection.begin();
          // 1 つのトランザクションで、決めた表の順に行をロックする
          if (targets.limited_items) {
            limited_item::restore_stocks(*transaction);
          }
          if (targets.raids) {
            raid::restore_raids(*transaction);
          }
          if (targets.guilds) {
            guild::restore_guilds(*transaction);
          }
          if (targets.rooms) {
            room::restore_rooms(*transaction);
          }
          if (targets.rankings) {
            ranking::restore_scores(*transaction);
          }
          if (targets.friend_requests) {
            friends::clear_friend_requests(*transaction);
          }
          if (targets.receipts) {
            shop::clear_receipts(*transaction);
          }
          // ほかの行を先にロックする。本来の処理も、記録を最後に変えるので、同じ
          // 順になり、デッドロックを防げる
          if (targets.idempotency) {
            idempotency::clear(*transaction);
          }
          transaction->commit();
          return std::monostate{};
        },
        [restore_settings](std::monostate /*unused*/) {
          return restore_settings();
        });
  };
}

}  // namespace ghost::admin
