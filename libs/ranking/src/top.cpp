#include "ghost/ranking/top.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/id.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/http/query.hpp"
#include "ghost/server/respond.hpp"
#include "ranking_event.hpp"

namespace ghost::ranking {
namespace {

// キャッシュに持つ人数。limit の上限と既定にもなる。
constexpr std::int64_t kMaxTopEntries = 100;

struct TopQuery {
  std::int64_t event_id;
  std::int64_t limit;
};

std::variant<TopQuery, http::Error> parse_top_query(
  const server::Exchange& exchange
) {
  const std::variant<std::int64_t, http::Error> id =
    server::parse_path_id(exchange, "event_id");
  if (const auto* error = std::get_if<http::Error>(&id)) {
    return *error;
  }
  const std::variant<http::QueryParameters, http::Error> parameters =
    http::parse_query(exchange.request.query);
  if (const auto* error = std::get_if<http::Error>(&parameters)) {
    return *error;
  }
  TopQuery query{
    .event_id = std::get<std::int64_t>(id), .limit = kMaxTopEntries
  };
  const auto& values = std::get<http::QueryParameters>(parameters);
  if (const http::QueryParameters::const_iterator it = values.find("limit");
      it != values.end()) {
    const std::optional<std::int64_t> limit = http::parse_id(it->second);
    if (!limit || *limit > kMaxTopEntries) {
      return http::invalid_parameter(
        "limit must be an integer between 1 and " +
        std::to_string(kMaxTopEntries)
      );
    }
    query.limit = *limit;
  }
  return query;
}

http::Response to_response(const Top& top, std::int64_t limit) {
  nlohmann::json entries = nlohmann::json::array();
  const std::size_t count =
    std::min(top.entries.size(), static_cast<std::size_t>(limit));
  for (std::size_t i = 0; i < count; ++i) {
    const TopEntry& entry = top.entries.at(i);
    entries.push_back(
      {{"rank", i + 1},
       {"user_id", entry.user_id},
       {"name", entry.name},
       {"score", entry.score}}
    );
  }
  return http::json_response(
    200, {{"event_id", top.event_id},
          {"aggregated_at", sim::to_utc_text(top.aggregated_at)},
          {"entries", std::move(entries)}}
  );
}

// 途中で失敗すると、aggregation を持つ処理が壊れ、役目が返る。
server::Step aggregate(
  const server::ExchangePtr& exchange,
  const sim::Clock& clock,
  const TopQuery& query,
  const std::shared_ptr<TopCache::Aggregation>& aggregation
) {
  const sim::CallDecision fault = exchange->take_database_fault();
  return server::Wait{
    .delay = fault.delay,
    .next = [exchange, &clock, query, aggregation, fault]() -> server::Step {
      if (fault.result != sim::CallResult::kSuccess) {
        return http::error_response(http::internal_error());
      }
      return server::on_worker(
        server::WorkerGroup::kGeneral,
        [&clock, query](db::Connection& connection) {
          const std::unique_ptr<db::Transaction> transaction =
            connection.begin();
          auto top = std::make_shared<const Top>(
            read_top(*transaction, query.event_id, clock)
          );
          transaction->commit();
          return top;
        },
        [exchange, query, aggregation](std::shared_ptr<const Top> top) {
          return server::Wait{
            .delay = exchange->take_delay(),
            .next = [query, aggregation, top = std::move(top)] {
              aggregation->complete(top);
              return to_response(*top, query.limit);
            }
          };
        }
      );
    }
  };
}

server::Step answer(
  const server::ExchangePtr& exchange,
  const sim::Clock& clock,
  TopCache& cache,
  const TopQuery& query
) {
  // 認証のときの時刻は使わない。
  // 待つ間に集計した結果より古く、切れたとみなしてしまう
  const TopCache::Lookup found = cache.find(query.event_id, clock.now());
  if (found.aggregation) {
    return aggregate(exchange, clock, query, found.aggregation);
  }
  if (found.top) {
    return to_response(*found.top, query.limit);
  }
  return server::Suspend{
    .start = [&cache, query](
               server::Wake wake
             ) { cache.wait(query.event_id, std::move(wake)); },
    .next = [exchange, &clock, &cache,
             query] { return answer(exchange, clock, cache, query); }
  };
}

}  // namespace

Top read_top(
  db::Transaction& transaction,
  std::int64_t event_id,
  const sim::Clock& clock
) {
  Top top{.event_id = event_id, .aggregated_at = clock.now(), .entries = {}};
  const db::Result result = transaction.execute(
    "SELECT s.user_id, u.name, s.best_score FROM ranking_scores AS s "
    "JOIN users AS u ON u.id = s.user_id WHERE s.event_id = $1 "
    "ORDER BY s.best_score DESC, s.achieved_at, s.user_id LIMIT $2",
    {event_id, kMaxTopEntries}
  );
  top.entries.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    top.entries.push_back(
      {.user_id = row.at(0).get<std::int64_t>(),
       .name = row.at(1).get<std::string>(),
       .score = row.at(2).get<std::int64_t>()}
    );
  }
  return top;
}

server::Handler top_handler(
  const master::Events& events,
  const sim::Clock& clock,
  TopCache& cache
) {
  return [&events, &clock,
          &cache](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_precheck(
      server::WorkerGroup::kGeneral, exchange, clock,
      [exchange](const auth::Authenticated& /*caller*/) {
        return parse_top_query(*exchange);
      },
      [&events](
        db::Transaction& /*transaction*/, const auth::Authenticated& /*caller*/,
        const TopQuery& query
      ) -> std::variant<TopQuery, http::Error> {
        const std::variant<const master::Event*, http::Error> event =
          find_event(events, query.event_id);
        if (const auto* error = std::get_if<http::Error>(&event)) {
          return *error;
        }
        return query;
      },
      [exchange, &clock, &cache](const TopQuery& query) {
        return answer(exchange, clock, cache, query);
      }
    );
  };
}

}  // namespace ghost::ranking
