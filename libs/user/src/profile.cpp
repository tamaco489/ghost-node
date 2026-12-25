#include "ghost/user/profile.hpp"

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>

#include "ghost/auth/auth.hpp"
#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/json_response.hpp"

namespace ghost::user {
namespace {

struct Profile {
  std::int64_t id;
  std::string name;
  std::int32_t level;
  db::Timestamp created_at;
};

std::variant<Profile, http::Error> read_profile(
    db::Transaction& transaction, const auth::Authenticated& caller) {
  const db::Result result = transaction.execute(
      "SELECT name, level, created_at FROM users WHERE id = $1",
      {caller.user_id});
  if (result.rows.empty()) {
    // 認証のあとに、ほかのトランザクションがユーザーを消した
    return auth::unauthorized();
  }
  const db::Row& row = result.rows.at(0);
  return Profile{.id = caller.user_id,
                 .name = row.at(0).get<std::string>(),
                 .level = row.at(1).get<std::int32_t>(),
                 .created_at = row.at(2).get<db::Timestamp>()};
}

http::Response to_response(const Profile& profile) {
  return http::json_response(
      200, {{"id", profile.id},
            {"name", profile.name},
            {"level", profile.level},
            {"created_at",
             sim::to_utc_text(std::chrono::floor<std::chrono::milliseconds>(
                 profile.created_at))}});
}

}  // namespace

server::Handler profile_handler(const sim::Clock& clock) {
  return [&clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock, read_profile,
        [exchange](Profile profile) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [profile = std::move(profile)] {
                                return to_response(profile);
                              }};
        });
  };
}

}  // namespace ghost::user
