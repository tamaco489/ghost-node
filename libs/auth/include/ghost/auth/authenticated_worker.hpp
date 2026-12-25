#pragma once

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

namespace ghost::auth {

// 認証を通ったリクエスト。
struct Authenticated {
  std::int64_t user_id;
  // 期限の判定に使った時刻。work を呼ぶ前に読んでいる。行のロックを待った
  // あとの時刻で判断する処理では使わず、ロックのあとに clock を読む
  sim::Clock::TimePoint now;
};

// 認証してから work をワーカーで動かし、確定したあとに、その値を then に渡す。
// 認証の要る処理は、すべてこの関数で作る。認証、work、確定を、1 つの
// トランザクションの中で続けて行う。
//
// work は、値か http::Error を std::variant<値, http::Error> で返す。
// - 認証に失敗すると、work を呼ばずに、その 401 をすぐに返す。401 をほかの
//   エラーより先に返すため、リクエストの中身の検査も work の中で行う
// - work が Error を返すと、work の変更を取り消し、そのエラーをすぐに返す
// - work が値を返すと確定する。そのあとにループのスレッドで then を呼ぶので、
//   ロックの外の遅延は then で待つ
// - 例外は 500 になり、変更は取り消す
//
// clock は参照を持ち続けるので、Server より長く生かす。
//
// 使い方 (行ロックを持ったまま待つときは、work の中で待つ):
//
//   return auth::on_authenticated_worker(
//       server::WorkerGroup::kGeneral, exchange, clock,
//       [](db::Transaction& transaction, const auth::Authenticated& caller)
//           -> std::variant<Item, http::Error> {
//         return find_item(transaction, caller.user_id);
//       },
//       [exchange](Item item) {
//         return server::Wait{.delay = exchange->take_delay(),
//                             .next = [item] { return to_response(item); }};
//       });
template <typename Work, typename Then>
[[nodiscard]] server::Offload on_authenticated_worker(
    server::WorkerGroup group, server::ExchangePtr exchange,
    const sim::Clock& clock, Work work, Then then) {
  using Result = std::decay_t<
      std::invoke_result_t<Work&, db::Transaction&, const Authenticated&>>;
  return server::on_worker(
      group,
      [exchange = std::move(exchange), &clock,
       work = std::move(work)](db::Connection& connection) mutable -> Result {
        const auto transaction = connection.begin();
        const auto now = clock.now();
        auto user = authenticate(
            *transaction, exchange->request.find_header("Authorization"), now);
        if (auto* error = std::get_if<http::Error>(&user)) {
          return std::move(*error);
        }
        const Authenticated caller{.user_id = std::get<std::int64_t>(user),
                                   .now = now};
        Result result = std::invoke(work, *transaction, caller);
        if (!std::holds_alternative<http::Error>(result)) {
          transaction->commit();
        }
        return result;
      },
      [then = std::move(then)](Result result) mutable -> server::Step {
        if (const auto* error = std::get_if<http::Error>(&result)) {
          return http::error_response(*error);
        }
        return std::invoke(then, std::get<0>(std::move(result)));
      });
}

// 一時オブジェクトの時計は、参照が残ったまま壊れるので受け取らない
template <typename Work, typename Then>
server::Offload on_authenticated_worker(server::WorkerGroup group,
                                        server::ExchangePtr exchange,
                                        const sim::Clock&& clock, Work work,
                                        Then then) = delete;

}  // namespace ghost::auth
