#include "ghost/auth/auth.hpp"

#include <chrono>
#include <optional>
#include <string_view>

#include "ghost/auth/token.hpp"

namespace ghost::auth {
namespace {

constexpr std::chrono::hours kAccessTokenLifetime{24};

// message は応答に出るので、トークンの値を入れない。
http::Error auth_error(std::string_view code, std::string_view message) {
  // 401 には WWW-Authenticate が必ず要る
  // DOC: https://www.rfc-editor.org/rfc/rfc9110.html#section-15.5.2
  return {.status = 401,
          .code = std::string(code),
          .message = std::string(message),
          .headers = {{"WWW-Authenticate", "Bearer"}}};
}

}  // namespace

http::Error unauthorized() {
  return auth_error("unauthorized", "token is missing or invalid");
}

std::variant<std::int64_t, http::Error> authenticate(
    db::Transaction& transaction, const std::string* authorization,
    sim::Clock::TimePoint now) {
  if (authorization == nullptr) {
    return unauthorized();
  }
  const auto user_id = parse_authorization(*authorization);
  if (!user_id) {
    return unauthorized();
  }
  const db::Result result = transaction.execute(
      "SELECT access_token_expires_at FROM users WHERE id = $1", {*user_id});
  if (result.rows.empty()) {
    return unauthorized();
  }
  if (now >= result.rows.at(0).at(0).get<db::Timestamp>()) {
    return auth_error("token_expired", "access token has expired");
  }
  return *user_id;
}

std::variant<RefreshedToken, http::Error> refresh(db::Transaction& transaction,
                                                  std::int64_t user_id,
                                                  sim::Clock::TimePoint now) {
  // 確かめてから書くまでの間に期限が変わらないように、ロックしてから読む。
  // READ COMMITTED では、待ったあとに確定した値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result result = transaction.execute(
      "SELECT refresh_token_expires_at FROM users WHERE id = $1 FOR UPDATE",
      {user_id});
  if (result.rows.empty()) {
    return unauthorized();
  }
  if (now >= result.rows.at(0).at(0).get<db::Timestamp>()) {
    return auth_error("refresh_token_expired", "refresh token has expired");
  }
  const auto expires_at = now + kAccessTokenLifetime;
  transaction.execute(
      "UPDATE users SET access_token_expires_at = $2 WHERE id = $1",
      {user_id, expires_at});
  return RefreshedToken{.access_token = make_access_token(user_id),
                        .expires_at = expires_at};
}

bool lock_user(db::Transaction& transaction, std::int64_t user_id) {
  return !transaction
              .execute("SELECT id FROM users WHERE id = $1 FOR UPDATE",
                       {user_id})
              .rows.empty();
}

}  // namespace ghost::auth
