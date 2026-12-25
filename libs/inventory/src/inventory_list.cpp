#include "ghost/inventory/inventory_list.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/http/pagination.hpp"
#include "ghost/http/query.hpp"

namespace ghost::inventory {
namespace {

constexpr http::PageLimits kPageLimits{.default_page_size = 20,
                                       .max_page_size = 100};

// 種類ごとの、アイテムの ID を並べた PostgreSQL の配列の文字列 ({1001,1002})。
// db::Value は配列を扱わないので、文字列で渡し、SQL の中で変換する。
// DOC: https://www.postgresql.org/docs/18/arrays.html
using IdArrays = std::map<std::string, std::string, std::less<>>;

struct InventoryQuery {
  // 絞り込む種類の ID の配列。値がなければ、絞り込まない
  std::optional<std::string> item_ids;
  http::PageRequest page;
};

IdArrays make_id_arrays(const master::Items& items) {
  IdArrays arrays;
  for (const auto& [category, ids] : items.ids_by_category()) {
    std::string array = "{";
    for (const std::int64_t id : ids) {
      if (array.size() > 1) {
        array += ',';
      }
      array += std::to_string(id);
    }
    array += '}';
    arrays.emplace(category, std::move(array));
  }
  return arrays;
}

std::variant<InventoryQuery, http::Error> parse_inventory_query(
    const std::string& query, const IdArrays& id_arrays) {
  const auto parameters = http::parse_query(query);
  if (const auto* error = std::get_if<http::Error>(&parameters)) {
    return *error;
  }
  const auto& values = std::get<http::QueryParameters>(parameters);
  const auto page = http::parse_page_request(values, kPageLimits);
  if (const auto* error = std::get_if<http::Error>(&page)) {
    return *error;
  }
  InventoryQuery parsed{.item_ids = std::nullopt,
                        .page = std::get<http::PageRequest>(page)};
  if (const auto it = values.find("category"); it != values.end()) {
    const auto found = id_arrays.find(it->second);
    if (found == id_arrays.end()) {
      return http::invalid_parameter(
          R"(category must be "weapon", "armor", "material", or "consumable")");
    }
    parsed.item_ids = found->second;
  }
  return parsed;
}

nlohmann::json to_json(const db::Row& row) {
  return {{"item_uid", row.at(0).get<std::int64_t>()},
          {"item_id", row.at(1).get<std::int64_t>()},
          {"quantity", row.at(2).get<std::int32_t>()},
          {"acquired_at",
           sim::to_utc_text(std::chrono::floor<std::chrono::milliseconds>(
               row.at(3).get<db::Timestamp>()))}};
}

std::variant<http::Response, http::Error> read_inventory(
    db::Transaction& transaction, std::int64_t user_id,
    const std::string& query_text, const IdArrays& id_arrays) {
  const auto parsed = parse_inventory_query(query_text, id_arrays);
  if (const auto* error = std::get_if<http::Error>(&parsed)) {
    return *error;
  }
  const auto& [item_ids, page] = std::get<InventoryQuery>(parsed);

  std::vector<db::Value> params{user_id};
  if (item_ids) {
    params.emplace_back(*item_ids);
  }
  // 件数と行の間にほかのトランザクションが枠を増減すると、件数がずれうる
  const db::Result count = transaction.execute(
      item_ids ? "SELECT count(*) FROM inventories "
                 "WHERE user_id = $1 AND item_id = ANY ($2::bigint[])"
               : "SELECT count(*) FROM inventories WHERE user_id = $1",
      params);

  nlohmann::json data = nlohmann::json::array();
  // 64 ビットの整数を超える位置は、最後のページを超えているので読まない
  if (page.offset) {
    params.emplace_back(page.page_size);
    params.emplace_back(*page.offset);
    const db::Result rows = transaction.execute(
        item_ids ? "SELECT item_uid, item_id, quantity, acquired_at "
                   "FROM inventories "
                   "WHERE user_id = $1 AND item_id = ANY ($2::bigint[]) "
                   "ORDER BY item_id, item_uid LIMIT $3 OFFSET $4"
                 : "SELECT item_uid, item_id, quantity, acquired_at "
                   "FROM inventories WHERE user_id = $1 "
                   "ORDER BY item_id, item_uid LIMIT $2 OFFSET $3",
        params);
    for (const db::Row& row : rows.rows) {
      data.push_back(to_json(row));
    }
  }
  return http::json_response(
      200, http::make_page_body(std::move(data), page,
                                count.rows.at(0).at(0).get<std::int64_t>()));
}

}  // namespace

server::Handler inventory_list_handler(const sim::Clock& clock,
                                       const master::Items& items) {
  // リクエストごとにコピーしないように、共有して持つ
  const auto id_arrays =
      std::make_shared<const IdArrays>(make_id_arrays(items));
  return [&clock,
          id_arrays](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange, id_arrays](db::Transaction& transaction,
                              const auth::Authenticated& caller) {
          return read_inventory(transaction, caller.user_id,
                                exchange->request.query, *id_arrays);
        },
        [exchange](http::Response response) {
          return server::Wait{
              .delay = exchange->take_delay(),
              .next = [response = std::move(response)] { return response; }};
        });
  };
}

}  // namespace ghost::inventory
