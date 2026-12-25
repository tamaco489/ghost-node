#include "ghost/master/items.hpp"

#include <charconv>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "ghost/db/error.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::master {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

[[noreturn]] void throw_no_data(const std::string& reason) {
  throw std::runtime_error(
      reason + "。just db-load all でデータを入れてから、もう一度起動する");
}

db::Result read_items(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    // db::Value は smallint を扱わないので、rarity を int に変える
    db::Result result = transaction->execute(
        "SELECT id, name, category, rarity::int, max_stack, stamina_recovery "
        "FROM items",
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

http::Response make_response(const db::Row& row) {
  nlohmann::json body = {{"id", row.at(0).get<std::int64_t>()},
                         {"name", row.at(1).get<std::string>()},
                         {"category", row.at(2).get<std::string>()},
                         {"rarity", row.at(3).get<std::int32_t>()},
                         {"max_stack", row.at(4).get<std::int32_t>()},
                         {"stamina_recovery", nullptr}};
  if (const auto recovery = row.at(5).get_optional<std::int32_t>()) {
    body["stamina_recovery"] = *recovery;
  }
  return http::json_response(200, body);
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
  for (const db::Row& row : result.rows) {
    responses_.emplace(row.at(0).get<std::int64_t>(), make_response(row));
  }
}

const http::Response* Items::find_response(std::int64_t id) const {
  const auto found = responses_.find(id);
  return found == responses_.end() ? nullptr : &found->second;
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
