#include "ghost/notice/notices.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <nlohmann/json.hpp>
#include <utility>

#include "ghost/db/loaded_table.hpp"
#include "ghost/http/if_none_match.hpp"
#include "ghost/http/json_response.hpp"
#include "ghost/http/sha256.hpp"
#include "ghost/server/respond.hpp"
#include "ghost/sim/truncate.hpp"

namespace ghost::notice {
namespace {

// マスターのバージョンと同じ長さにする
constexpr std::size_t kEtagLength = 12;

db::Result read_notices(db::Connection& connection) {
  const auto transaction = connection.begin();
  db::Result result = db::execute_on_loaded_table(
      *transaction, "SELECT id, title, body, published_at FROM notices",
      "お知らせの表 (notices) がない");
  transaction->commit();
  return result;
}

nlohmann::json to_json(const Notice& notice) {
  return {{"id", notice.id},
          {"title", notice.title},
          {"body", notice.body},
          {"published_at", sim::to_utc_text(notice.published_at)}};
}

// now に公開しているお知らせを返す、ETag を付けた 200 の応答。
// if_none_match が ETag と一致すれば、本文のない 304 にする。
http::Response make_response(const Notices& notices, sim::Clock::TimePoint now,
                             const std::string* if_none_match) {
  nlohmann::json data = nlohmann::json::array();
  for (const Notice& notice : notices.notices()) {
    if (notice.published_at <= now) {
      data.push_back(to_json(notice));
    }
  }
  http::Response response =
      http::json_response(200, {{"data", std::move(data)}});
  const std::string etag =
      "\"" + http::sha256_hex(response.body).substr(0, kEtagLength) + "\"";
  if (if_none_match != nullptr &&
      http::if_none_match_matches(*if_none_match, etag)) {
    response = {.status = 304};
  }
  response.headers.push_back({.name = "ETag", .value = etag});
  return response;
}

}  // namespace

Notices::Notices(db::Connection& connection) {
  const db::Result result = read_notices(connection);
  if (result.rows.empty()) {
    db::throw_no_data("お知らせ (notices) が 1 件もない");
  }
  notices_.reserve(result.rows.size());
  for (const db::Row& row : result.rows) {
    notices_.push_back({.id = row.at(0).get<std::int64_t>(),
                        .title = row.at(1).get<std::string>(),
                        .body = row.at(2).get<std::string>(),
                        .published_at = sim::floor_to_milliseconds(
                            row.at(3).get<db::Timestamp>())});
  }
  // SQL では並べない。切り捨てる前の時刻で並び、同じ時刻の ID の順がずれうる
  std::ranges::sort(notices_, std::ranges::greater{}, [](const Notice& notice) {
    return std::pair(notice.published_at, notice.id);
  });
}

server::Handler notice_list_handler(const Notices& notices,
                                    const sim::Clock& clock) {
  return
      [&notices, &clock](const server::ExchangePtr& exchange) -> server::Step {
        return server::respond_after_delay(
            exchange,
            make_response(notices, clock.now(),
                          exchange->request.find_header("If-None-Match")));
      };
}

}  // namespace ghost::notice
