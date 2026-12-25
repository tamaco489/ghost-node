#include "ghost/idempotency/idempotency.hpp"

#include <chrono>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "ghost/db/error.hpp"
#include "ghost/master/no_data.hpp"
#include "request_identity.hpp"

namespace ghost::idempotency {
namespace {

constexpr std::chrono::hours kLifetime{24};

// http::json_response の Content-Type
constexpr std::string_view kContentType = "application/json";

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

// 登録できなかったキーの記録から、返すものを決める。
// 呼ぶのは 1 か所で、取り違えると、どの記録とも合わずにテストが失敗する
std::variant<Registration, http::Error> read_existing(
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    db::Transaction& transaction, std::int64_t user_id, const std::string& key,
    const std::string& hash) {
  const db::Result result = transaction.execute(
      "SELECT request_hash, status, response_status, response_body "
      "FROM idempotency_keys WHERE user_id = $1 AND key = $2",
      {user_id, key});
  if (result.rows.empty()) {
    // 登録の文が行をロックしているので、ほかの処理は消せない
    throw std::logic_error("登録できなかった冪等性キーの記録がない");
  }
  const db::Row& row = result.rows.at(0);
  if (row.at(0).get<std::string>() != hash) {
    return http::Error{
        .status = 422,
        .code = "idempotency_key_mismatch",
        .message = "Idempotency-Key was already used for a different request"};
  }
  if (row.at(1).get<std::string>() == "processing") {
    return http::Error{
        .status = 409,
        .code = "idempotency_key_in_use",
        .message = "a request with the same Idempotency-Key is in progress"};
  }
  return http::Response{.status = row.at(2).get<std::int32_t>(),
                        .content_type = std::string(kContentType),
                        .body = row.at(3).get<std::string>()};
}

// 保存しない部分があると、再送に同じ応答を返せない。
void require_storable(const http::Response& response) {
  if (response.status < 200 || response.status > 299 ||
      response.content_type != kContentType || !response.headers.empty()) {
    throw std::logic_error(
        "保存する応答は、ヘッダーのない、200〜299 の JSON にする");
  }
}

std::variant<http::Response, http::Error> run_and_commit(
    db::Connection& connection, const Attempt& attempt, const Work& work) {
  const auto transaction = connection.begin();
  auto result = work(*transaction);
  const auto* response = std::get_if<http::Response>(&result);
  if (response == nullptr) {
    return result;
  }
  require_storable(*response);
  const db::Result completed = transaction->execute(
      "UPDATE idempotency_keys SET status = 'completed', "
      "response_status = $4, response_body = $5 "
      "WHERE user_id = $1 AND key = $2 AND attempt_id = $3 "
      "AND status = 'processing'",
      {attempt.user_id, attempt.key, attempt.attempt_id, response->status,
       response->body});
  if (completed.affected_rows != 1) {
    throw std::runtime_error("処理の途中で、冪等性キーの登録がなくなった");
  }
  transaction->commit();
  return result;
}

}  // namespace

std::variant<Registration, http::Error> register_key(
    db::Transaction& transaction, std::int64_t user_id, const std::string& key,
    const server::Exchange& exchange, sim::Clock::TimePoint now) {
  if (!is_valid_key(key)) {
    return http::invalid_parameter(
        "Idempotency-Key must be 1 to 64 printable ASCII characters without "
        "spaces");
  }
  const std::string hash = request_hash(exchange.request);
  // 同時に来ても、1 つの文で決まるので、登録できるのは 1 つだけになる。
  // WHERE に合わない行もロックされるので、続けて読むまでの間に変わらない
  // DOC: https://www.postgresql.org/docs/18/sql-insert.html
  const db::Result registered = transaction.execute(
      "INSERT INTO idempotency_keys AS i "
      "(user_id, key, endpoint, request_hash, status, created_at) "
      "VALUES ($1, $2, $3, $4, 'processing', $5) "
      "ON CONFLICT (user_id, key) DO UPDATE SET "
      "attempt_id = EXCLUDED.attempt_id, endpoint = EXCLUDED.endpoint, "
      "request_hash = EXCLUDED.request_hash, status = 'processing', "
      "response_status = NULL, response_body = NULL, "
      "created_at = EXCLUDED.created_at "
      "WHERE i.status = 'completed' AND i.created_at <= $6 "
      "RETURNING attempt_id",
      {user_id, key, exchange.request.method + " " + exchange.pattern, hash,
       now, now - kLifetime});
  if (registered.rows.empty()) {
    return read_existing(transaction, user_id, key, hash);
  }
  return Attempt{.user_id = user_id,
                 .key = key,
                 .attempt_id = registered.rows.at(0).at(0).get<std::int64_t>()};
}

std::variant<http::Response, http::Error> run_registered(
    db::Connection& connection, const Attempt& attempt, const Work& work) {
  try {
    auto result = run_and_commit(connection, attempt, work);
    if (std::holds_alternative<http::Error>(result)) {
      release(connection, attempt);
    }
    return result;
  } catch (...) {
    release(connection, attempt);
    throw;
  }
}

void release(db::Connection& connection, const Attempt& attempt) {
  try {
    const auto transaction = connection.begin();
    // 確定したかが分からない失敗のあとにも呼ばれる。status を見ないと、完了した
    // 記録を消し、再送で二重に処理する
    transaction->execute(
        "DELETE FROM idempotency_keys WHERE user_id = $1 AND key = $2 "
        "AND attempt_id = $3 AND status = 'processing'",
        {attempt.user_id, attempt.key, attempt.attempt_id});
    transaction->commit();
  } catch (const std::exception& error) {
    // 投げると、呼ぶ側が返すエラーを隠す。記録は処理中のまま残り、起動し直すと
    // 消える
    std::cerr << std::string("冪等性キーを消せない: ") + error.what() + "\n";
  }
}

void discard_unfinished(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    transaction->execute(
        "DELETE FROM idempotency_keys WHERE status = 'processing'", {});
  } catch (const db::Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      master::throw_no_data("冪等性キーの表 (idempotency_keys) がない");
    }
    throw;
  }
  transaction->commit();
}

void clear(db::Transaction& transaction) {
  transaction.execute("DELETE FROM idempotency_keys", {});
}

}  // namespace ghost::idempotency
