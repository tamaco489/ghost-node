#include "ghost/admin/token_list_handler.hpp"

#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/token.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/http/pagination.hpp"
#include "ghost/http/query.hpp"
#include "ghost/sim/truncate.hpp"

namespace ghost::admin {
namespace {

constexpr http::PageLimits kPageLimits{
  .default_page_size = 1000,
  .max_page_size = 10000
};

struct Token {
  std::int64_t user_id;
  db::Timestamp access_token_expires_at;
  db::Timestamp refresh_token_expires_at;
};

struct TokenPage {
  http::PageRequest request;
  std::int64_t total_count = 0;
  std::vector<Token> tokens;
};

struct TokenQuery {
  std::string status;
  http::PageRequest page;
};

std::variant<TokenQuery, http::Error> parse_token_query(
  const std::string& query
) {
  const std::variant<http::QueryParameters, http::Error> parameters =
    http::parse_query(query);
  if (const auto* error = std::get_if<http::Error>(&parameters)) {
    return *error;
  }
  const auto& values = std::get<http::QueryParameters>(parameters);
  const std::variant<http::PageRequest, http::Error> page =
    http::parse_page_request(values, kPageLimits);
  if (const auto* error = std::get_if<http::Error>(&page)) {
    return *error;
  }
  std::string status = "all";
  if (const http::QueryParameters::const_iterator it = values.find("status");
      it != values.end()) {
    status = it->second;
  }
  if (status != "valid" && status != "expired" && status != "all") {
    return http::invalid_parameter(
      R"(status must be "valid", "expired", or "all")"
    );
  }
  return TokenQuery{
    .status = std::move(status), .page = std::get<http::PageRequest>(page)
  };
}

// $1 は今の時刻、$2 は status。条件は定数で、外から来た値は引数で渡す。
constexpr const char* kCondition =
  "($2 = 'all' OR ($2 = 'valid' AND access_token_expires_at > $1) "
  "OR ($2 = 'expired' AND access_token_expires_at <= $1))";

TokenPage read_tokens(
  db::Connection& connection,
  const TokenQuery& query,
  db::Timestamp now
) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  TokenPage page{.request = query.page, .total_count = 0, .tokens = {}};
  const db::Result count = transaction->execute(
    std::string("SELECT count(*) FROM users WHERE ") + kCondition,
    {now, query.status}
  );
  page.total_count = count.rows.at(0).at(0).get<std::int64_t>();
  // 64 ビットの整数を超える位置は、最後のページを超えているので読まない
  if (query.page.offset) {
    const db::Result rows = transaction->execute(
      std::string(
        "SELECT id, access_token_expires_at, refresh_token_expires_at "
        "FROM users WHERE "
      ) +
        kCondition + " ORDER BY id LIMIT $3 OFFSET $4",
      {now, query.status, query.page.page_size, *query.page.offset}
    );
    for (const db::Row& row : rows.rows) {
      page.tokens.push_back(
        {.user_id = row.at(0).get<std::int64_t>(),
         .access_token_expires_at = row.at(1).get<db::Timestamp>(),
         .refresh_token_expires_at = row.at(2).get<db::Timestamp>()}
      );
    }
  }
  transaction->commit();
  return page;
}

std::string to_text(db::Timestamp time) {
  return sim::to_utc_text(sim::floor_to_milliseconds(time));
}

nlohmann::json to_json(const Token& token) {
  return {
    {"user_id", token.user_id},
    {"access_token", auth::make_access_token(token.user_id)},
    {"access_token_expires_at", to_text(token.access_token_expires_at)},
    {"refresh_token", auth::make_refresh_token(token.user_id)},
    {"refresh_token_expires_at", to_text(token.refresh_token_expires_at)}
  };
}

// 最大 1 万件を組み立てるので、イベントループを止めないようにワーカーで呼ぶ。
http::Response to_response(const TokenPage& page) {
  nlohmann::json data = nlohmann::json::array();
  for (const Token& token : page.tokens) {
    data.push_back(to_json(token));
  }
  return http::json_response(
    200, http::make_page_body(std::move(data), page.request, page.total_count)
  );
}

}  // namespace

server::Handler token_list_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    std::variant<TokenQuery, http::Error> query =
      parse_token_query(exchange->request.query);
    if (const auto* error = std::get_if<http::Error>(&query)) {
      return http::error_response(*error);
    }
    // 今の時刻は 1 回だけ読み、ページの数と中身で同じ値を使う
    const db::Timestamp now = clock.now();
    return server::on_worker(
      server::WorkerGroup::kAdmin,
      [query = std::get<TokenQuery>(std::move(query)),
       now](db::Connection& connection) {
        return to_response(read_tokens(connection, query, now));
      },
      [](http::Response response) { return response; }
    );
  };
}

}  // namespace ghost::admin
