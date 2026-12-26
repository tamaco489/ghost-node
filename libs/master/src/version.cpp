#include "ghost/master/version.hpp"

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

#include "ghost/db/loaded_table.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/truncate.hpp"

namespace ghost::master {
namespace {

db::Result read_meta(db::Connection& connection) {
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  db::Result result = db::execute_on_loaded_table(
    *transaction, "SELECT version, loaded_at FROM master_meta",
    "マスターの情報の表 (master_meta) がない"
  );
  transaction->commit();
  return result;
}

}  // namespace

Version::Version(db::Connection& connection) {
  const db::Result result = read_meta(connection);
  if (result.rows.empty()) {
    db::throw_no_data("マスターの情報 (master_meta) が 1 行もない");
  }
  const db::Row& row = result.rows.at(0);
  version_ = row.at(0).get<std::string>();
  const sim::Clock::TimePoint updated_at =
    sim::floor_to_milliseconds(row.at(1).get<db::Timestamp>());
  response_ = http::json_response(
    200, {{"version", version_}, {"updated_at", sim::to_utc_text(updated_at)}}
  );
}

server::Handler version_handler(const Version& version) {
  return [response = version.response()](
           const server::ExchangePtr& exchange
         ) -> server::Step {
    const http::Response* const body = &response;
    return server::Wait{.delay = exchange->take_delay(), .next = [body] {
                          return *body;
                        }};
  };
}

}  // namespace ghost::master
