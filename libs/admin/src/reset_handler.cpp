#include "ghost/admin/reset_handler.hpp"

#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/idempotency/idempotency.hpp"
#include "ghost/limited_item/stock.hpp"

namespace ghost::admin {
namespace {

struct Targets {
  bool limited_items = false;
  bool idempotency = false;
  bool clock = false;
  bool random = false;
  bool latency = false;
};

std::variant<Targets, http::Error> parse_targets(const std::string& text) {
  http::JsonBody body(text.empty() ? "{}" : text);
  const auto names = body.optional_strings("targets");
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  if (!names) {
    return Targets{.limited_items = true,
                   .idempotency = true,
                   .clock = true,
                   .random = true,
                   .latency = true};
  }
  Targets targets;
  for (const std::string& name : *names) {
    if (name == "limited_items") {
      targets.limited_items = true;
    } else if (name == "idempotency") {
      targets.idempotency = true;
    } else if (name == "clock") {
      targets.clock = true;
    } else if (name == "random") {
      targets.random = true;
    } else if (name == "latency") {
      targets.latency = true;
    } else {
      return http::invalid_parameter(
          R"(targets must contain only "limited_items", "idempotency", )"
          R"("clock", "random", and "latency")");
    }
  }
  return targets;
}

}  // namespace

server::Handler reset_handler(sim::AdjustableClock& clock, sim::Random& random,
                              sim::Injection& injection) {
  return [&clock, &random,
          &injection](const server::ExchangePtr& exchange) -> server::Step {
    const auto parsed = parse_targets(exchange->request.body);
    if (const auto* error = std::get_if<http::Error>(&parsed)) {
      return http::error_response(*error);
    }
    const auto targets = std::get<Targets>(parsed);
    // 時刻を変えるので、ループのスレッドで呼ぶ (clock_handler)
    const auto restore_settings = [&clock, &random, &injection, targets] {
      if (targets.clock) {
        clock.use_real();
      }
      if (targets.random) {
        random.reseed(sim::Random::kDefaultSeed);
      }
      if (targets.latency) {
        injection.restore_endpoints();
      }
      return http::Response{.status = 204};
    };
    if (!targets.limited_items && !targets.idempotency) {
      return restore_settings();
    }
    return server::on_worker(
        server::WorkerGroup::kAdmin,
        [targets](db::Connection& connection) {
          const auto transaction = connection.begin();
          if (targets.limited_items) {
            limited_item::restore_stocks(*transaction);
          }
          // 在庫を先にロックする。本来の処理も、記録を最後に変えるので、同じ順に
          // なり、デッドロックを防げる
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
