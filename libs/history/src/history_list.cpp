#include "ghost/history/history_list.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/http/pagination.hpp"
#include "ghost/http/query.hpp"

namespace ghost::history {
namespace {

constexpr http::PageLimits kPageLimits{.default_page_size = 20,
                                       .max_page_size = 100};

constexpr std::array<std::string_view, 4> kTypes{
    "gacha", "paid_currency_purchase", "limited_item_purchase", "synthesis"};

struct HistoryQuery {
  // 値がなければ、絞り込まない
  std::optional<std::string> type;
  http::PageRequest page;
};

struct HistoryPage {
  std::int64_t page;
  http::Response response;
};

std::variant<HistoryQuery, http::Error> parse_history_query(
    const std::string& query) {
  const auto parameters = http::parse_query(query);
  if (const auto* error = std::get_if<http::Error>(&parameters)) {
    return *error;
  }
  const auto& values = std::get<http::QueryParameters>(parameters);
  const auto page = http::parse_page_request(values, kPageLimits);
  if (const auto* error = std::get_if<http::Error>(&page)) {
    return *error;
  }
  HistoryQuery parsed{.type = std::nullopt,
                      .page = std::get<http::PageRequest>(page)};
  if (const auto it = values.find("type"); it != values.end()) {
    if (std::ranges::find(kTypes, it->second) == kTypes.end()) {
      return http::invalid_parameter(
          R"(type must be "gacha", "paid_currency_purchase", )"
          R"("limited_item_purchase", or "synthesis")");
    }
    parsed.type = it->second;
  }
  return parsed;
}

nlohmann::json to_json(const db::Row& row) {
  return {{"id", row.at(0).get<std::int64_t>()},
          {"type", row.at(1).get<std::string>()},
          {"summary", row.at(2).get<std::string>()},
          {"created_at",
           sim::to_utc_text(std::chrono::floor<std::chrono::milliseconds>(
               row.at(3).get<db::Timestamp>()))}};
}

std::variant<HistoryPage, http::Error> read_histories(
    db::Transaction& transaction, std::int64_t user_id,
    const std::string& query_text) {
  const auto parsed = parse_history_query(query_text);
  if (const auto* error = std::get_if<http::Error>(&parsed)) {
    return *error;
  }
  const auto& [type, page] = std::get<HistoryQuery>(parsed);

  std::vector<db::Value> params{user_id};
  if (type) {
    params.emplace_back(*type);
  }
  // 件数と行の間にほかのトランザクションが行を足すと、件数が 1 つずれうる
  const db::Result count = transaction.execute(
      type ? "SELECT count(*) FROM histories WHERE user_id = $1 AND type = $2"
           : "SELECT count(*) FROM histories WHERE user_id = $1",
      params);

  nlohmann::json data = nlohmann::json::array();
  // 64 ビットの整数を超える位置は、最後のページを超えているので読まない
  if (page.offset) {
    params.emplace_back(page.page_size);
    params.emplace_back(*page.offset);
    const db::Result rows = transaction.execute(
        type ? "SELECT id, type, summary, created_at FROM histories "
               "WHERE user_id = $1 AND type = $2 "
               "ORDER BY created_at DESC, id DESC LIMIT $3 OFFSET $4"
             : "SELECT id, type, summary, created_at FROM histories "
               "WHERE user_id = $1 "
               "ORDER BY created_at DESC, id DESC LIMIT $2 OFFSET $3",
        params);
    for (const db::Row& row : rows.rows) {
      data.push_back(to_json(row));
    }
  }
  return HistoryPage{.page = page.page,
                     .response = http::json_response(
                         200, http::make_page_body(
                                  std::move(data), page,
                                  count.rows.at(0).at(0).get<std::int64_t>()))};
}

}  // namespace

server::Handler history_list_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](db::Transaction& transaction,
                   const auth::Authenticated& caller) {
          return read_histories(transaction, caller.user_id,
                                exchange->request.query);
        },
        [exchange](HistoryPage page) {
          return server::Wait{.delay = exchange->take_delay(page.page),
                              .next = [response = std::move(page.response)] {
                                return response;
                              }};
        });
  };
}

}  // namespace ghost::history
