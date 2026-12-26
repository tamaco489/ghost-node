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
  // 期限の判定に使った時刻。work を呼ぶ前に読んでいる。
  // DB の障害の遅延を待つと、その分だけ古い。
  // 行のロックを待ったあとの時刻で判断する処理では使わず、
  // ロックのあとに clock を読む
  sim::Clock::TimePoint now;
};

namespace detail {

// 認証と検査を通ったリクエスト。
template <typename Arguments>
struct Checked {
  Authenticated caller;
  Arguments arguments;
};

// validate が検査して返す値の型。
template <typename Validate>
using ArgumentsOf = std::variant_alternative_t<
    0, std::decay_t<std::invoke_result_t<Validate&, const Authenticated&>>>;

// work が返す、値か http::Error の型。
template <typename Work, typename Arguments>
using ResultOf =
    std::decay_t<std::invoke_result_t<Work&, db::Transaction&,
                                      const Authenticated&, const Arguments&>>;

// 認証してから、validate を呼ぶ。
template <typename Validate>
std::variant<Checked<ArgumentsOf<Validate>>, http::Error> check(
    db::Transaction& transaction, const server::Exchange& exchange,
    const sim::Clock& clock, Validate& validate) {
  const auto now = clock.now();
  auto user = authenticate(transaction,
                           exchange.request.find_header("Authorization"), now);
  if (auto* error = std::get_if<http::Error>(&user)) {
    return std::move(*error);
  }
  const Authenticated caller{.user_id = std::get<std::int64_t>(user),
                             .now = now};
  auto validated = std::invoke(validate, caller);
  if (auto* error = std::get_if<http::Error>(&validated)) {
    return std::move(*error);
  }
  return Checked<ArgumentsOf<Validate>>{
      .caller = caller, .arguments = std::get<0>(std::move(validated))};
}

// work を動かし、値を返せば確定する。Error なら、確定せずに返す。
template <typename Result, typename Work, typename Arguments>
Result work_and_commit(db::Transaction& transaction, Work& work,
                       const Checked<Arguments>& checked) {
  Result result =
      std::invoke(work, transaction, checked.caller, checked.arguments);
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
// 認証の要る処理は、この関数か on_authenticated_precheck で作る。
//
// 認証、validate、DB の障害、work の順に進む。
// validate は、認証を通ったリクエストを受け取って中身を検査し、
// 検査した値か http::Error を std::variant<値, http::Error> で返す。
// work には、その値を最後の引数で渡す。
// work も、値か http::Error を std::variant<値, http::Error> で返す。
// - 認証に失敗すると、その 401 をすぐに返す
// - validate が Error を返すと、そのエラーをすぐに返す。
//   validate では DB を使わない
// - DB の障害は、ここまで進んだリクエストだけで、1 回だけ引く。
//   失敗なら、work を呼ばずに 500 を返す
// - work が Error を返すと、work の変更を取り消し、そのエラーをすぐに返す
// - work が値を返すと確定する。
//   そのあとにループのスレッドで then を呼ぶ。
//   そのため、ロックの外の遅延は then で待つ
// - 例外は 500 になり、変更は取り消す
//
// DB の障害の遅延がなければ、
// 認証、work、確定を、1 つのトランザクションの中で続けて行う。
// 遅延があれば、認証のトランザクションを終え、
// 接続とワーカーを返してから、ループのタイマーで待つ。
// そのあとの work は、別のトランザクションで動き、認証はやり直さない。
// 待つ間に、ユーザーの行が変わるか消えることがある。
//
// clock は参照を持ち続けるので、Server より長く生かす。
//
// 使い方 (行ロックを持ったまま待つときは、work の中で待つ):
//
//   return auth::on_authenticated_worker(
//       server::WorkerGroup::kGeneral, exchange, clock,
//       [exchange](const auth::Authenticated&)
//           -> std::variant<std::int64_t, http::Error> {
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
  using Arguments = detail::ArgumentsOf<Validate>;
  using Result = detail::ResultOf<Work, Arguments>;
  // 障害を引いたリクエスト
  struct Accepted {
    detail::Checked<Arguments> checked;
    sim::CallDecision fault;
  };
  using Outcome = std::variant<Result, Accepted>;
  return server::on_worker(
      group,
      [exchange = std::move(exchange), &clock, validate = std::move(validate),
       work](db::Connection& connection) mutable -> Outcome {
        const auto transaction = connection.begin();
        auto checked = detail::check(*transaction, *exchange, clock, validate);
        if (auto* error = std::get_if<http::Error>(&checked)) {
          return Result(std::move(*error));
        }
        Accepted accepted{.checked = std::get<0>(std::move(checked)),
                          .fault = exchange->take_database_fault()};
        if (accepted.fault.delay > std::chrono::milliseconds::zero()) {
          return accepted;
        }
        if (accepted.fault.result != sim::CallResult::kSuccess) {
          return Result(http::internal_error());
        }
        return detail::work_and_commit<Result>(*transaction, work,
                                               accepted.checked);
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
                  [checked = std::move(accepted.checked),
                   work = std::move(work)](
                      db::Connection& connection) mutable -> Result {
                    const auto transaction = connection.begin();
                    return detail::work_and_commit<Result>(*transaction, work,
                                                           checked);
                  },
                  [then = std::move(then)](Result result) mutable {
                    return detail::respond(std::move(result), then);
                  });
            }};
      });
}

// 検査するものがない処理では、validate を省く。work には、値を渡さない。
// work の中でリクエストの中身を検査すると、DB の障害を引いたあとになる。
// そのため、障害に当たったリクエストには、400 ではなく 500 を返す。
template <typename Work, typename Then>
[[nodiscard]] server::Offload on_authenticated_worker(
    server::WorkerGroup group, server::ExchangePtr exchange,
    const sim::Clock& clock, Work work, Then then) {
  return on_authenticated_worker(
      group, std::move(exchange), clock,
      [](const Authenticated& /*unused*/) {
        return std::variant<std::monostate, http::Error>();
      },
      [work = std::move(work)](db::Transaction& transaction,
                               const Authenticated& caller,
                               std::monostate /*unused*/) mutable {
        return std::invoke(work, transaction, caller);
      },
      std::move(then));
}

// 本来の処理の前に、別のトランザクションで済ませることがある処理で使う。
// 冪等性のキーを登録する処理や、外部を呼んでから付与する処理など。
//
// 認証、validate、work、確定、then の順に進む。
// DB の障害を引かないことのほかは、
// validate を渡す on_authenticated_worker と同じ。
//
// 本来の処理は、then から先で、呼ぶ側が別のトランザクションで行う。
// そこまで進んだリクエストだけで、DB の障害を 1 回引く。
// 登録済みのキーの再送のように、then で応答が決まるなら引かない。
// 遅延はタイマーで待つ。
// 失敗なら、本来の処理のトランザクションの最初で、
// http::internal_error() を返す。
//
//   return auth::on_authenticated_precheck(
//       server::WorkerGroup::kGeneral, exchange, clock, validate,
//       register_key,
//       [exchange](Registered registered) -> server::Step {
//         const auto fault = exchange->take_database_fault();
//         return server::Wait{
//             .delay = fault.delay, .next = [registered, fault] {
//               return server::on_worker(
//                   server::WorkerGroup::kGeneral,
//                   [registered, fault](db::Connection& connection)
//                       -> std::variant<Grant, http::Error> {
//                     const auto transaction = connection.begin();
//                     if (fault.result != sim::CallResult::kSuccess) {
//                       return http::internal_error();
//                     }
//                     Grant grant = add_grant(*transaction, registered);
//                     transaction->commit();
//                     return grant;
//                   },
//                   to_response);
//             }};
//       });
template <typename Validate, typename Work, typename Then>
[[nodiscard]] server::Offload on_authenticated_precheck(
    server::WorkerGroup group, server::ExchangePtr exchange,
    const sim::Clock& clock, Validate validate, Work work, Then then) {
  using Result = detail::ResultOf<Work, detail::ArgumentsOf<Validate>>;
  return server::on_worker(
      group,
      [exchange = std::move(exchange), &clock, validate = std::move(validate),
       work = std::move(work)](db::Connection& connection) mutable -> Result {
        const auto transaction = connection.begin();
        auto checked = detail::check(*transaction, *exchange, clock, validate);
        if (auto* error = std::get_if<http::Error>(&checked)) {
          return std::move(*error);
        }
        return detail::work_and_commit<Result>(*transaction, work,
                                               std::get<0>(checked));
      },
      [then = std::move(then)](Result result) mutable {
        return detail::respond(std::move(result), then);
      });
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

template <typename Validate, typename Work, typename Then>
server::Offload on_authenticated_precheck(server::WorkerGroup group,
                                          server::ExchangePtr exchange,
                                          const sim::Clock&& clock,
                                          Validate validate, Work work,
                                          Then then) = delete;

}  // namespace ghost::auth
