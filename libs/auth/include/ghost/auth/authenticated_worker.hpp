#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>
#include <variant>

#include "ghost/auth/auth.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::auth {

// 認証を通ったリクエスト。
struct Authenticated {
  std::int64_t user_id;
  // 期限の判定に使った時刻。work を呼ぶ前に読んでいて、DB
  // の障害の遅延を待つと、
  // その分だけ古い。行のロックを待ったあとの時刻で判断する処理では使わず、
  // ロックのあとに clock を読む
  sim::Clock::TimePoint now;
};

namespace detail {

// work を動かし、値を返せば確定する。Error なら、確定せずに返す。
template <typename Result, typename Work, typename Arguments>
Result work_and_commit(db::Transaction& transaction, Work& work,
                       const Authenticated& caller,
                       const Arguments& arguments) {
  Result result = std::invoke(work, transaction, caller, arguments);
  if (!std::holds_alternative<http::Error>(result)) {
    transaction.commit();
  }
  return result;
}

template <typename Result, typename Then>
server::Step respond(Result result, Then& then) {
  if (const auto* error = std::get_if<http::Error>(&result)) {
    return http::error_response(*error);
  }
  return std::invoke(then, std::get<0>(std::move(result)));
}

}  // namespace detail

// 認証してから work をワーカーで動かし、確定したあとに、その値を then に渡す。
// 認証の要る処理は、すべてこの関数で作る。
//
// 認証、validate、DB の障害、work の順に進む。validate は引数を取らずに、
// リクエストの中身を検査し、検査した値か http::Error を
// std::variant<値, http::Error> で返す。work には、その値を最後の引数で渡し、
// work も、値か http::Error を std::variant<値, http::Error> で返す。
// - 認証に失敗すると、その 401 をすぐに返す
// - validate が Error を返すと、そのエラーをすぐに返す。validate では DB を
//   使わない
// - DB の障害は、ここまで進んだリクエストだけで、1 回だけ引く。失敗なら、work
// を
//   呼ばずに 500 を返す
// - work が Error を返すと、work の変更を取り消し、そのエラーをすぐに返す
// - work が値を返すと確定する。そのあとにループのスレッドで then を呼ぶので、
//   ロックの外の遅延は then で待つ
// - 例外は 500 になり、変更は取り消す
//
// DB の障害の遅延がなければ、認証、work、確定を、1 つのトランザクションの中で
// 続けて行う。遅延があれば、認証のトランザクションを終え、接続とワーカーを
// 返してから、ループのタイマーで待つ。そのあとの work
// は、別のトランザクションで
// 動き、認証はやり直さない。待つ間に、ユーザーの行が変わるか消えることがある。
//
// clock は参照を持ち続けるので、Server より長く生かす。
//
// 使い方 (行ロックを持ったまま待つときは、work の中で待つ):
//
//   return auth::on_authenticated_worker(
//       server::WorkerGroup::kGeneral, exchange, clock,
//       [exchange]() -> std::variant<std::int64_t, http::Error> {
//         const auto id = http::parse_id(exchange->parameters.at("item_id"));
//         if (!id) {
//           return http::invalid_id("item_id");
//         }
//         return *id;
//       },
//       [](db::Transaction& transaction, const auth::Authenticated& caller,
//          std::int64_t id) -> std::variant<Item, http::Error> {
//         return find_item(transaction, caller.user_id, id);
//       },
//       [exchange](Item item) {
//         return server::Wait{.delay = exchange->take_delay(),
//                             .next = [item] { return to_response(item); }};
//       });
template <typename Validate, typename Work, typename Then>
[[nodiscard]] server::Offload on_authenticated_worker(
    server::WorkerGroup group, server::ExchangePtr exchange,
    const sim::Clock& clock, Validate validate, Work work, Then then) {
  using Arguments =
      std::variant_alternative_t<0,
                                 std::decay_t<std::invoke_result_t<Validate&>>>;
  using Result = std::decay_t<std::invoke_result_t<
      Work&, db::Transaction&, const Authenticated&, const Arguments&>>;
  // 認証と検査を通り、障害を引いたリクエスト
  struct Accepted {
    Authenticated caller;
    Arguments arguments;
    sim::CallDecision fault;
  };
  using Outcome = std::variant<Result, Accepted>;
  return server::on_worker(
      group,
      [exchange = std::move(exchange), &clock, validate = std::move(validate),
       work](db::Connection& connection) mutable -> Outcome {
        const auto transaction = connection.begin();
        const auto now = clock.now();
        auto user = authenticate(
            *transaction, exchange->request.find_header("Authorization"), now);
        if (auto* error = std::get_if<http::Error>(&user)) {
          return Result(std::move(*error));
        }
        auto validated = std::invoke(validate);
        if (auto* error = std::get_if<http::Error>(&validated)) {
          return Result(std::move(*error));
        }
        Accepted accepted{
            .caller = {.user_id = std::get<std::int64_t>(user), .now = now},
            .arguments = std::get<0>(std::move(validated)),
            .fault = exchange->take_database_fault()};
        if (accepted.fault.delay > std::chrono::milliseconds::zero()) {
          return accepted;
        }
        if (accepted.fault.result != sim::CallResult::kSuccess) {
          return Result(http::internal_error());
        }
        return detail::work_and_commit<Result>(
            *transaction, work, accepted.caller, accepted.arguments);
      },
      [group, work, then](Outcome outcome) mutable -> server::Step {
        if (auto* result = std::get_if<Result>(&outcome)) {
          return detail::respond(std::move(*result), then);
        }
        auto& accepted = std::get<Accepted>(outcome);
        const auto delay = accepted.fault.delay;
        return server::Wait{
            .delay = delay,
            .next = [group, accepted = std::move(accepted),
                     work = std::move(work),
                     then = std::move(then)]() mutable -> server::Step {
              if (accepted.fault.result != sim::CallResult::kSuccess) {
                return http::error_response(http::internal_error());
              }
              return server::on_worker(
                  group,
                  [accepted = std::move(accepted), work = std::move(work)](
                      db::Connection& connection) mutable -> Result {
                    const auto transaction = connection.begin();
                    return detail::work_and_commit<Result>(*transaction, work,
                                                           accepted.caller,
                                                           accepted.arguments);
                  },
                  [then = std::move(then)](Result result) mutable {
                    return detail::respond(std::move(result), then);
                  });
            }};
      });
}

// 検査するものがない処理では、validate を省く。work には、値を渡さない。
// work の中でリクエストの中身を検査すると、DB の障害を引いたあとになるので、
// 障害に当たったリクエストには、400 ではなく 500 を返す。
template <typename Work, typename Then>
[[nodiscard]] server::Offload on_authenticated_worker(
    server::WorkerGroup group, server::ExchangePtr exchange,
    const sim::Clock& clock, Work work, Then then) {
  return on_authenticated_worker(
      group, std::move(exchange), clock,
      [] { return std::variant<std::monostate, http::Error>(); },
      [work = std::move(work)](db::Transaction& transaction,
                               const Authenticated& caller,
                               std::monostate /*unused*/) mutable {
        return std::invoke(work, transaction, caller);
      },
      std::move(then));
}

// 一時オブジェクトの時計は、参照が残ったまま壊れるので受け取らない
template <typename Validate, typename Work, typename Then>
server::Offload on_authenticated_worker(server::WorkerGroup group,
                                        server::ExchangePtr exchange,
                                        const sim::Clock&& clock,
                                        Validate validate, Work work,
                                        Then then) = delete;
template <typename Work, typename Then>
server::Offload on_authenticated_worker(server::WorkerGroup group,
                                        server::ExchangePtr exchange,
                                        const sim::Clock&& clock, Work work,
                                        Then then) = delete;

}  // namespace ghost::auth
