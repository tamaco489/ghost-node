#include "ghost/ranking/scores.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "ghost/auth/authenticated_worker.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/http/json_response.hpp"
#include "ranking_event.hpp"

namespace ghost::ranking {
namespace {

constexpr std::int64_t kMaxScore = 999'999'999;

struct ScoreRequest {
  const master::Event* event;
  std::int64_t score;
};

// イベントはマスターから探し、DB は使わない。validate で呼ぶので、404 では
// DB の障害を引かない
std::variant<const master::Event*, http::Error> find_event(
    const master::Events& events, std::int64_t id) {
  const master::Event* event = find_ranking_event(events, id);
  if (event == nullptr) {
    return event_not_found(id);
  }
  return event;
}

std::variant<ScoreRequest, http::Error> parse_score(
    const server::Exchange& exchange, const master::Events& events) {
  const auto id = parse_event_id(exchange);
  if (const auto* error = std::get_if<http::Error>(&id)) {
    return *error;
  }
  http::JsonBody body(exchange.request.body);
  const auto score = body.required_integer("score", 0, kMaxScore);
  if (auto error = body.finish(http::UnknownFields::kIgnore)) {
    return *std::move(error);
  }
  const auto event = find_event(events, std::get<std::int64_t>(id));
  if (const auto* error = std::get_if<http::Error>(&event)) {
    return *error;
  }
  return ScoreRequest{.event = std::get<const master::Event*>(event),
                      .score = score};
}

std::variant<const master::Event*, http::Error> parse_event(
    const server::Exchange& exchange, const master::Events& events) {
  const auto id = parse_event_id(exchange);
  if (const auto* error = std::get_if<http::Error>(&id)) {
    return *error;
  }
  return find_event(events, std::get<std::int64_t>(id));
}

http::Response to_response(const ScoreSubmission& submission) {
  return http::json_response(200, {{"event_id", submission.event_id},
                                   {"best_score", submission.best_score},
                                   {"updated", submission.updated}});
}

http::Response to_response(const MyRank& rank) {
  nlohmann::json body = {{"event_id", rank.event_id},
                         {"rank", nullptr},
                         {"score", nullptr},
                         {"total_participants", rank.total_participants}};
  if (rank.rank) {
    body["rank"] = *rank.rank;
  }
  if (rank.score) {
    body["score"] = *rank.score;
  }
  return http::json_response(200, body);
}

}  // namespace

std::variant<ScoreSubmission, http::Error> submit_score(
    db::Transaction& transaction, const master::Event& event,
    std::int64_t user_id, std::int64_t score, const sim::Clock& clock,
    const std::function<void()>& wait_in_lock) {
  // ロックを取る文では、その行だけを読む。スコアの表を一緒に読むと、待ったあとに、
  // その表だけ古い値が返る
  // DOC: https://www.postgresql.org/docs/18/transaction-iso.html
  const db::Result locked = transaction.execute(
      "SELECT event_id FROM ranking_events WHERE event_id = $1 FOR UPDATE",
      {event.id});
  if (locked.rows.empty()) {
    throw std::runtime_error("ランキングのイベントが ranking_events にない");
  }
  wait_in_lock();
  const auto now = clock.now();
  if (now < event.starts_at || now >= event.ends_at) {
    return http::Error{.status = 409,
                       .code = "event_not_active",
                       .message = "ranking event " + std::to_string(event.id) +
                                  " is not active"};
  }

  const db::Result current = transaction.execute(
      "SELECT best_score FROM ranking_scores "
      "WHERE event_id = $1 AND user_id = $2",
      {event.id, user_id});
  if (current.rows.empty()) {
    transaction.execute(
        "INSERT INTO ranking_scores (event_id, user_id, best_score, "
        "achieved_at) VALUES ($1, $2, $3, $4)",
        {event.id, user_id, score, now});
    return ScoreSubmission{
        .event_id = event.id, .best_score = score, .updated = true};
  }
  const auto best = current.rows.at(0).at(0).get<std::int64_t>();
  if (score <= best) {
    return ScoreSubmission{
        .event_id = event.id, .best_score = best, .updated = false};
  }
  transaction.execute(
      "UPDATE ranking_scores SET best_score = $3, achieved_at = $4 "
      "WHERE event_id = $1 AND user_id = $2",
      {event.id, user_id, score, now});
  return ScoreSubmission{
      .event_id = event.id, .best_score = score, .updated = true};
}

MyRank read_my_rank(db::Transaction& transaction, std::int64_t event_id,
                    std::int64_t user_id) {
  // スコアを送っていなければ、左外部結合の m の列がすべて NULL になる
  const db::Result result = transaction.execute(
      "SELECT (SELECT count(*) FROM ranking_scores WHERE event_id = $1), "
      "m.best_score, "
      "(SELECT count(*) + 1 FROM ranking_scores AS o WHERE o.event_id = $1 "
      "AND (o.best_score > m.best_score OR (o.best_score = m.best_score "
      "AND (o.achieved_at < m.achieved_at OR (o.achieved_at = m.achieved_at "
      "AND o.user_id < m.user_id))))) "
      "FROM (SELECT 1) AS one LEFT JOIN ranking_scores AS m "
      "ON m.event_id = $1 AND m.user_id = $2",
      {event_id, user_id});
  const db::Row& row = result.rows.at(0);
  MyRank rank{.event_id = event_id,
              .rank = std::nullopt,
              .score = row.at(1).get_optional<std::int64_t>(),
              .total_participants = row.at(0).get<std::int64_t>()};
  if (rank.score) {
    rank.rank = row.at(2).get<std::int64_t>();
  }
  return rank;
}

void restore_scores(db::Transaction& transaction) {
  // UPDATE や DELETE だけでは、行をロックする順番を決められない。番号の順に
  // そろえ、ほかの処理とのデッドロックを防ぐ
  // DOC: https://www.postgresql.org/docs/18/explicit-locking.html#LOCKING-DEADLOCKS
  transaction.execute(
      "SELECT event_id FROM ranking_events ORDER BY event_id FOR UPDATE", {});
  // すべてのイベントの行をロックしたので、処理中のスコアの送信はもうない
  transaction.execute("DELETE FROM ranking_scores", {});
  transaction.execute(
      "INSERT INTO ranking_scores (event_id, user_id, best_score, achieved_at) "
      "SELECT event_id, user_id, best_score, achieved_at "
      "FROM ranking_initial_scores",
      {});
}

server::Handler score_handler(const master::Events& events,
                              const sim::Clock& clock) {
  return
      [&events, &clock](const server::ExchangePtr& exchange) -> server::Step {
        return auth::on_authenticated_worker(
            server::WorkerGroup::kContention, exchange, clock,
            [exchange, &events](const auth::Authenticated& /*caller*/) {
              return parse_score(*exchange, events);
            },
            [exchange, &clock](db::Transaction& transaction,
                               const auth::Authenticated& caller,
                               const ScoreRequest& request) {
              return submit_score(
                  transaction, *request.event, caller.user_id, request.score,
                  clock, [&exchange] {
                    // 1 つの行の取り合いを再現するため、トランザクションを
                    // 開いたまま、ワーカーのスレッドで待つ
                    std::this_thread::sleep_for(exchange->take_delay());
                  });
            },
            [](const ScoreSubmission& submission) {
              return to_response(submission);
            });
      };
}

server::Handler my_rank_handler(const master::Events& events,
                                const sim::Clock& clock) {
  return [&events,
          &clock](const server::ExchangePtr& exchange) -> server::Step {
    return auth::on_authenticated_worker(
        server::WorkerGroup::kGeneral, exchange, clock,
        [exchange, &events](const auth::Authenticated& /*caller*/) {
          return parse_event(*exchange, events);
        },
        [](db::Transaction& transaction, const auth::Authenticated& caller,
           const master::Event* event) -> std::variant<MyRank, http::Error> {
          return read_my_rank(transaction, event->id, caller.user_id);
        },
        [exchange](const MyRank& rank) {
          return server::Wait{.delay = exchange->take_delay(),
                              .next = [rank] { return to_response(rank); }};
        });
  };
}

}  // namespace ghost::ranking
