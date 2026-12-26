#include "ghost/master/items.hpp"

#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "ghost/db/loaded_table.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/if_none_match.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/server/respond.hpp"

namespace ghost::master {
namespace {

db::Result read_items(db::Connection& connection) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  // db::Value は smallint を扱わないので、rarity を int に変える。
  // 一覧の並びを決めるため、ID の昇順で読む
  db::Result result = db::execute_on_loaded_table(
    *transaction,
    "SELECT id, name, category, rarity::int, max_stack, stamina_recovery "
    "FROM items ORDER BY id",
    "アイテムのマスターの表 (items) がない"
  );
  transaction->commit();
  return result;
}

nlohmann::json make_json(const db::Row& row) {
  nlohmann::json body = {
    {"id", row.at(0).get<std::int64_t>()},
    {"name", row.at(1).get<std::string>()},
    {"category", row.at(2).get<std::string>()},
    {"rarity", row.at(3).get<std::int32_t>()},
    {"max_stack", row.at(4).get<std::int32_t>()},
    {"stamina_recovery", nullptr}
  };
  if (const auto recovery = row.at(5).get_optional<std::int32_t>()) {
    body["stamina_recovery"] = *recovery;
  }
  return body;
}

}  // namespace

Items::Items(db::Connection& connection) {
  const db::Result result = read_items(connection);
  if (result.rows.empty()) {
    db::throw_no_data("アイテムのマスター (items) が 1 件もない");
  }
  items_.reserve(result.rows.size());
  responses_.reserve(result.rows.size());
  nlohmann::json list = nlohmann::json::array();
  for (const db::Row& row : result.rows) {
    const nlohmann::json item = make_json(row);
    items_.emplace(
      row.at(0).get<std::int64_t>(),
      Item{
        .rarity = row.at(3).get<std::int32_t>(),
        .max_stack = row.at(4).get<std::int32_t>(),
        .stamina_recovery = row.at(5).get_optional<std::int32_t>()
      }
    );
    responses_.emplace(
      row.at(0).get<std::int64_t>(), http::json_response(200, item)
    );
    // 知らない種類は、表の制約で入らない
    ids_by_category_.at(row.at(2).get<std::string>())
      .push_back(row.at(0).get<std::int64_t>());
    list.push_back(item);
  }
  list_ = http::json_response(200, {{"data", std::move(list)}});
}

const Item* Items::find(std::int64_t id) const {
  const std::unordered_map<std::int64_t, Item>::const_iterator found =
    items_.find(id);
  return found == items_.end() ? nullptr : &found->second;
}

const Item& Items::get(std::int64_t id, std::string_view missing) const {
  const Item* item = find(id);
  if (item == nullptr) {
    throw std::runtime_error(std::string(missing));
  }
  return *item;
}

const http::Response* Items::find_response(std::int64_t id) const {
  const std::unordered_map<std::int64_t, http::Response>::const_iterator found =
    responses_.find(id);
  return found == responses_.end() ? nullptr : &found->second;
}

server::Handler item_list_handler(const Items& items, const Version& version) {
  const std::string etag = "\"" + version.version() + "\"";
  http::Response ok = items.list_response();
  ok.headers.push_back({.name = "ETag", .value = etag});
  http::Response not_modified = {
    .status = 304, .headers = {{.name = "ETag", .value = etag}}
  };
  return [ok = std::move(ok), not_modified = std::move(not_modified),
          etag](const server::ExchangePtr& exchange) -> server::Step {
    const std::string* condition =
      exchange->request.find_header("If-None-Match");
    const bool unchanged =
      condition != nullptr && http::if_none_match_matches(*condition, etag);
    const http::Response* response = unchanged ? &not_modified : &ok;
    return server::Wait{.delay = exchange->take_delay(), .next = [response] {
                          return *response;
                        }};
  };
}

server::Handler item_handler(const Items& items) {
  return [&items](const server::ExchangePtr& exchange) -> server::Step {
    const std::variant<std::int64_t, http::Error> parsed =
      server::parse_path_id(*exchange, "item_id");
    if (const auto* error = std::get_if<http::Error>(&parsed)) {
      return http::error_response(*error);
    }
    const auto id = std::get<std::int64_t>(parsed);
    const http::Response* response = items.find_response(id);
    if (response == nullptr) {
      return http::error_response(
        {.status = 404,
         .code = "item_not_found",
         .message = "item " + std::to_string(id) + " was not found"}
      );
    }
    return server::Wait{.delay = exchange->take_delay(), .next = [response] {
                          return *response;
                        }};
  };
}

}  // namespace ghost::master
