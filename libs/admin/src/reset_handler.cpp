#include "ghost/admin/reset_handler.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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

struct TargetName {
  std::string_view name;
  bool Targets::* selected;
};

// targets に書ける名前。並びは、エラーの文章に出す順
constexpr std::array kTargetNames = {
  TargetName{"limited_items", &Targets::limited_items},
  TargetName{"guilds", &Targets::guilds},
  TargetName{"friend_requests", &Targets::friend_requests},
  TargetName{"raids", &Targets::raids},
  TargetName{"rankings", &Targets::rankings},
  TargetName{"rooms", &Targets::rooms},
  TargetName{"receipts", &Targets::receipts},
  TargetName{"idempotency", &Targets::idempotency},
  TargetName{"clock", &Targets::clock},
  TargetName{"random", &Targets::random},
  TargetName{"latency", &Targets::latency},
  TargetName{"faults", &Targets::faults},
};

struct TableReset {
  bool Targets::* selected;
  void (*restore)(db::Transaction& transaction);
};

// DB の表を戻す対象。並びは、行をロックする順。変えるとデッドロックになりうる
constexpr std::array kTableResets = {
  TableReset{&Targets::limited_items, limited_item::restore_stocks},
  TableReset{&Targets::raids, raid::restore_raids},
  TableReset{&Targets::guilds, guild::restore_guilds},
  TableReset{&Targets::rooms, room::clear_rooms},
  TableReset{&Targets::rankings, ranking::restore_scores},
  TableReset{&Targets::friend_requests, friends::clear_friend_requests},
  TableReset{&Targets::receipts, shop::clear_receipts},
  // ほかの行を先にロックする。
  // 本来の処理も、記録を最後に変えるので、同じ順になり、デッドロックを防げる
  TableReset{&Targets::idempotency, idempotency::clear},
};

Targets all_targets() {
  Targets targets;
  for (const TargetName& target : kTargetNames) {
    targets.*target.selected = true;
  }
  return targets;
}

// 知らない名前があるときの文章。書ける名前を、すべて並べる
std::string unknown_target_message() {
  std::string message = "targets must contain only ";
  for (std::size_t i = 0; i < kTargetNames.size(); ++i) {
    message += std::format(R"("{}")", kTargetNames.at(i).name);
    if (i + 2 < kTargetNames.size()) {
      message += ", ";
    }
    if (i + 2 == kTargetNames.size()) {
      message += ", and ";
    }
  }
  return message;
}

std::variant<Targets, http::Error> parse_targets(const std::string& text) {
  http::JsonBody body(text.empty() ? "{}" : text);
  const std::optional<std::vector<std::string>> names =
    body.optional_strings("targets");
  if (std::optional<http::Error> error =
        body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  if (!names) {
    return all_targets();
  }
  Targets targets;
  for (const std::string& name : *names) {
    const TargetName* found =
      std::ranges::find(kTargetNames, name, &TargetName::name);
    if (found == kTargetNames.end()) {
      return http::invalid_parameter(unknown_target_message());
    }
    targets.*found->selected = true;
  }
  return targets;
}

}  // namespace

server::Handler reset_handler(
  sim::AdjustableClock& clock,
  sim::Random& random,
  sim::Injection& injection,
  ranking::TopCache& ranking_cache
) {
  return [&clock, &random, &injection,
          &ranking_cache](const server::ExchangePtr& exchange) -> server::Step {
    const std::variant<Targets, http::Error> parsed =
      parse_targets(exchange->request.body);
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
    const bool changes_tables =
      std::ranges::any_of(kTableResets, [&targets](const TableReset& reset) {
        return targets.*reset.selected;
      });
    if (!changes_tables) {
      return restore_settings();
    }
    return server::on_worker(
      server::WorkerGroup::kAdmin,
      [targets](db::Connection& connection) {
        const std::unique_ptr<db::Transaction> transaction = connection.begin();
        // 1 つのトランザクションで、決めた表の順に行をロックする
        for (const TableReset& reset : kTableResets) {
          if (targets.*reset.selected) {
            reset.restore(*transaction);
          }
        }
        transaction->commit();
        return std::monostate{};
      },
      [restore_settings](std::monostate /*unused*/) {
        return restore_settings();
      }
    );
  };
}

}  // namespace ghost::admin
