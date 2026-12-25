#include "ghost/present/present_list.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/http/pagination.hpp"
#include "ghost/http/query.hpp"
#include "ghost/present/presents.hpp"

namespace ghost::present {
namespace {

constexpr http::PageLimits kPageLimits{.default_page_size = 20,
                                       .max_page_size = 100};

std::variant<http::PageRequest, http::Error> parse_page(
    const std::string& query) {
  const auto parameters = http::parse_query(query);
  if (const auto* error = std::get_if<http::Error>(&parameters)) {
    return *error;
  }
  return http::parse_page_request(std::get<http::QueryParameters>(parameters),
                                  kPageLimits);
}

std::variant<http::Response, http::Error> read_page(
    db::Transaction& transaction, const auth::Authenticated& caller,
    const http::PageRequest& page) {
  // 件数と行の間にほかのトランザクションが行を足すと、件数が 1 つずれうる
  const db::Result count = transaction.execute(
      "SELECT count(*) FROM presents WHERE user_id = $1 "
      "AND received_at IS NULL AND (expires_at IS NULL OR expires_at > $2)",
      {caller.user_id, caller.now});

  nlohmann::json data = nlohmann::json::array();
  // 64 ビットの整数を超える位置は、最後のページを超えているので読まない
  if (page.offset) {
    const db::Result rows = transaction.execute(
        "SELECT id, reward_type, item_id, quantity, message, created_at, "
        "expires_at FROM presents WHERE user_id = $1 "
        "AND received_at IS NULL AND (expires_at IS NULL OR expires_at > $2) "
        "ORDER BY created_at DESC, id DESC LIMIT $3 OFFSET $4",
        {caller.user_id, caller.now, page.page_size, *page.offset});
    for (const db::Row& row : rows.rows) {
      const Present present = to_present(row);
      nlohmann::json element = to_json(present);
      element["id"] = present.id;
      data.push_back(std::move(element));
    }
  }
  return http::json_response(
      200, http::make_page_body(std::move(data), page,
                                count.rows.at(0).at(0).get<std::int64_t>()));
}

}  // namespace

server::Handler present_list_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange](const auth::Authenticated& /*caller*/) {
          return parse_page(exchange->request.query);
        },
        read_page,
        [exchange](http::Response response) {
          return server::Wait{
              .delay = exchange->take_delay(),
              .next = [response = std::move(response)] { return response; }};
        });
  };
}

}  // namespace ghost::present
