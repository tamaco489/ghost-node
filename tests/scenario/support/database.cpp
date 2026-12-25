#include "support/database.hpp"

#include <array>
#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <system_error>

namespace ghost::scenario {
namespace {

struct Clear {
  void operator()(PGresult* result) const { PQclear(result); }
};
using ResultPtr = std::unique_ptr<PGresult, Clear>;

const char* environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-scenario で動かす");
  }
  return value;
}

ResultPtr run(PGconn* connection, const std::string& sql) {
  ResultPtr result(PQexec(connection, sql.c_str()));
  const ExecStatusType status = PQresultStatus(result.get());
  if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
    const char* sqlstate = PQresultErrorField(result.get(), PG_DIAG_SQLSTATE);
    throw std::runtime_error("SQL に失敗した (SQLSTATE " +
                             std::string(sqlstate == nullptr ? "" : sqlstate) +
                             "): " + sql);
  }
  return result;
}

}  // namespace

Database::Database() {
  constexpr std::array<const char*, 6> kKeywords = {
      "host", "user", "password", "dbname", "connect_timeout", nullptr};
  const std::array<const char*, 6> values = {
      environment("GHOST_SCENARIO_DB_HOST"),
      environment("GHOST_SCENARIO_DB_USER"),
      environment("GHOST_SCENARIO_DB_PASSWORD"),
      environment("GHOST_SCENARIO_DB_NAME"),
      "10",
      nullptr};
  connection_.reset(PQconnectdbParams(kKeywords.data(), values.data(), 0));
  if (PQstatus(connection_.get()) != CONNECTION_OK) {
    throw std::runtime_error("テストから DB に接続できない");
  }
}

void Database::execute(const std::string& sql) { run(connection_.get(), sql); }

std::int64_t Database::integer(const std::string& sql) {
  const ResultPtr result = run(connection_.get(), sql);
  if (PQntuples(result.get()) != 1 || PQnfields(result.get()) != 1) {
    throw std::runtime_error("1 行 1 列ではない: " + sql);
  }
  const std::string text = PQgetvalue(result.get(), 0, 0);
  const char* end = text.data() + text.size();
  std::int64_t value = 0;
  const auto [last, error] = std::from_chars(text.data(), end, value);
  if (error != std::errc() || last != end) {
    throw std::runtime_error("整数ではない: " + sql);
  }
  return value;
}

}  // namespace ghost::scenario
