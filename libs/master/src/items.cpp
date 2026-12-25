#include "ghost/master/items.hpp"

#include <charconv>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

#include "ghost/db/error.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/if_none_match.hpp"
#include "ghost/http/json_response.hpp"
#include "no_data.hpp"

namespace ghost::master {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

db::Result read_items(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    // db::Value は smallint を扱わないので、rarity を int に変える。
    // 一覧の並びを決めるため、ID の昇順で読む
    db::Result result = transaction->execute(
        "SELECT id, name, category, rarity::int, max_stack, stamina_recovery "
        "FROM items ORDER BY id",
        {});
    transaction->commit();
    return result;
  } catch (const db::Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      throw_no_data("アイテムのマスターの表 (items) がない");
    }
    throw;
  }
}

nlohmann::json make_json(const db::Row& row) {
  nlohmann::json body = {{"id", row.at(0).get<std::int64_t>()},
                         {"name", row.at(1).get<std::string>()},
                         {"category", row.at(2).get<std::string>()},
                         {"rarity", row.at(3).get<std::int32_t>()},
                         {"max_stack", row.at(4).get<std::int32_t>()},
                         {"stamina_recovery", nullptr}};
  if (const auto recovery = row.at(5).get_optional<std::int32_t>()) {
    body["stamina_recovery"] = *recovery;
  }
  return body;
}

std::optional<std::int64_t> parse_id(std::string_view text) {
  // from_chars は、負の数と先頭の 0 を読めてしまう
  if (text.empty() || text.front() < '1' || text.front() > '9') {
    return std::nullopt;
  }
  std::int64_t id = 0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const auto [parsed_end, error] = std::from_chars(begin, end, id);
  if (error != std::errc{} || parsed_end != end) {
    return std::nullopt;
  }
  return id;
}

}  // namespace

Items::Items(db::Connection& connection) {
  const db::Result result = read_items(connection);
  if (result.rows.empty()) {
    throw_no_data("アイテムのマスター (items) が 1 件もない");
  }
  responses_.reserve(result.rows.size());
  nlohmann::json list = nlohmann::json::array();
  for (const db::Row& row : result.rows) {
    const nlohmann::json item = make_json(row);
    responses_.emplace(row.at(0).get<std::int64_t>(),
                       http::json_response(200, item));
    list.push_back(item);
  }
  list_ = http::json_response(200, {{"data", std::move(list)}});
}

const http::Response* Items::find_response(std::int64_t id) const {
  const auto found = responses_.find(id);
  return found == responses_.end() ? nullptr : &found->second;
}

server::Handler item_list_handler(const Items& items, const Version& version) {
  const std::string etag = "\"" + version.version() + "\"";
  http::Response ok = items.list_response();
  ok.headers.push_back({.name = "ETag", .value = etag});
  http::Response not_modified = {.status = 304,
                                 .headers = {{.name = "ETag", .value = etag}}};
  return [ok = std::move(ok), not_modified = std::move(not_modified),
          etag](const server::ExchangePtr& exchange) -> server::Step {
    const std::string* condition =
        exchange->request.find_header("If-None-Match");
    const bool unchanged =
        condition != nullptr && http::if_none_match_matches(*condition, etag);
    const http::Response* response = unchanged ? &not_modified : &ok;
    return server::Wait{.delay = exchange->take_delay(),
                        .next = [response] { return *response; }};
  };
}

server::Handler item_handler(const Items& items) {
  return [&items](const server::ExchangePtr& exchange) -> server::Step {
    const auto id = parse_id(exchange->parameters.at("item_id"));
    if (!id) {
      return http::error_response(
          {.status = 400,
           .code = "invalid_parameter",
           .message = "item_id must be an integer greater than or equal to 1"});
    }
    const http::Response* response = items.find_response(*id);
    if (response == nullptr) {
      return http::error_response(
          {.status = 404,
           .code = "item_not_found",
           .message = "item " + std::to_string(*id) + " was not found"});
    }
    return server::Wait{.delay = exchange->take_delay(),
                        .next = [response] { return *response; }};
  };
}

}  // namespace ghost::master
