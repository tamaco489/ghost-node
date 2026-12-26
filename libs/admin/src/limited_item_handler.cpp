#include "ghost/admin/limited_item_handler.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "date_time.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/limited_item/stock.hpp"
#include "ghost/server/respond.hpp"

namespace ghost::admin {
namespace {

constexpr std::int64_t kMaxStockTotal = 1'000'000'000;
constexpr std::int64_t kMaxPricePaidGems = 1'000'000'000'000'000;

std::variant<limited_item::StockChange, http::Error> parse_change(
  const std::string& text
) {
  http::JsonBody body(text);
  const std::optional<std::int64_t> stock_total =
    body.optional_integer("stock_total", 0, kMaxStockTotal);
  const std::optional<std::int64_t> price_paid_gems =
    body.optional_integer("price_paid_gems", 0, kMaxPricePaidGems);
  const std::optional<std::string> starts_at_text =
    body.optional_string("sale_starts_at");
  const std::optional<std::string> ends_at_text =
    body.optional_string("sale_ends_at");
  const std::optional<bool> clear_records =
    body.optional_boolean("clear_records");
  if (std::optional<http::Error> error =
        body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  std::variant<std::optional<sim::Clock::TimePoint>, http::Error> starts_at =
    parse_optional_date_time("sale_starts_at", starts_at_text);
  if (auto* error = std::get_if<http::Error>(&starts_at)) {
    return std::move(*error);
  }
  std::variant<std::optional<sim::Clock::TimePoint>, http::Error> ends_at =
    parse_optional_date_time("sale_ends_at", ends_at_text);
  if (auto* error = std::get_if<http::Error>(&ends_at)) {
    return std::move(*error);
  }

  limited_item::StockChange change{
    .price_paid_gems = price_paid_gems,
    .sale_starts_at = std::get<0>(starts_at),
    .sale_ends_at = std::get<0>(ends_at),
    .clear_records = clear_records.value_or(false)
  };
  if (stock_total) {
    change.stock_total = static_cast<std::int32_t>(*stock_total);
  }
  return change;
}

server::Step change_limited_item(const server::ExchangePtr& exchange) {
  const std::variant<std::int64_t, http::Error> id =
    server::parse_path_id(*exchange, "limited_item_id");
  if (const auto* error = std::get_if<http::Error>(&id)) {
    return http::error_response(*error);
  }
  const std::variant<limited_item::StockChange, http::Error> change =
    parse_change(exchange->request.body);
  if (const auto* error = std::get_if<http::Error>(&change)) {
    return http::error_response(*error);
  }
  return server::on_transaction(
    server::WorkerGroup::kAdmin,
    [id = std::get<std::int64_t>(id),
     change = std::get<limited_item::StockChange>(change)](
      db::Transaction& transaction
    ) { return limited_item::change_stock(transaction, id, change); },
    [](const limited_item::LimitedItem& item) {
      return http::json_response(200, limited_item::to_json(item, "none"));
    }
  );
}

}  // namespace

server::Handler limited_item_handler() { return change_limited_item; }

}  // namespace ghost::admin
