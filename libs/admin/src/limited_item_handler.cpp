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
#include "ghost/http/id.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/limited_item/stock.hpp"

namespace ghost::admin {
namespace {

constexpr std::int64_t kMaxStockTotal = 1'000'000'000;
constexpr std::int64_t kMaxPricePaidGems = 1'000'000'000'000'000;

using StockResult = std::variant<limited_item::LimitedItem, http::Error>;

std::variant<limited_item::StockChange, http::Error> parse_change(
    const std::string& text) {
  http::JsonBody body(text);
  const auto stock_total =
      body.optional_integer("stock_total", 0, kMaxStockTotal);
  const auto price_paid_gems =
      body.optional_integer("price_paid_gems", 0, kMaxPricePaidGems);
  const auto starts_at_text = body.optional_string("sale_starts_at");
  const auto ends_at_text = body.optional_string("sale_ends_at");
  const auto clear_records = body.optional_boolean("clear_records");
  if (auto error = body.finish(http::UnknownFields::kReject)) {
    return *std::move(error);
  }
  auto starts_at = parse_optional_date_time("sale_starts_at", starts_at_text);
  if (auto* error = std::get_if<http::Error>(&starts_at)) {
    return std::move(*error);
  }
  auto ends_at = parse_optional_date_time("sale_ends_at", ends_at_text);
  if (auto* error = std::get_if<http::Error>(&ends_at)) {
    return std::move(*error);
  }

  limited_item::StockChange change{
      .price_paid_gems = price_paid_gems,
      .sale_starts_at = std::get<0>(starts_at),
      .sale_ends_at = std::get<0>(ends_at),
      .clear_records = clear_records.value_or(false)};
  if (stock_total) {
    change.stock_total = static_cast<std::int32_t>(*stock_total);
  }
  return change;
}

}  // namespace

server::Step change_limited_item(const server::ExchangePtr& exchange) {
  const auto id = http::parse_id(exchange->parameters.at("limited_item_id"));
  if (!id) {
    return http::error_response(http::invalid_id("limited_item_id"));
  }
  const auto change = parse_change(exchange->request.body);
  if (const auto* error = std::get_if<http::Error>(&change)) {
    return http::error_response(*error);
  }
  return server::on_worker(
      server::WorkerGroup::kAdmin,
      [id = *id, change = std::get<limited_item::StockChange>(change)](
          db::Connection& connection) -> StockResult {
        const auto transaction = connection.begin();
        auto result = limited_item::change_stock(*transaction, id, change);
        if (!std::holds_alternative<http::Error>(result)) {
          transaction->commit();
        }
        return result;
      },
      [](const StockResult& result) {
        if (const auto* error = std::get_if<http::Error>(&result)) {
          return http::error_response(*error);
        }
        return http::json_response(
            200, limited_item::to_json(
                     std::get<limited_item::LimitedItem>(result), "none"));
      });
}

}  // namespace ghost::admin
