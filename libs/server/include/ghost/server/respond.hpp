#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"

// 機能の処理を組み立てるときに、繰り返し使う部品。
namespace ghost::server {

// 注入した遅延を、ループのタイマーで待ってから response を返す。
// units は、遅延に比例させる件数。take_delay を 1 回呼ぶ。
// 行のロックを持ったまま待つときは、wait_in_row_lock を使う。
[[nodiscard]] Step respond_after_delay(const ExchangePtr& exchange,
                                       http::Response response,
                                       std::int64_t units = 0);

// 行のロックを持ったまま、注入した遅延をワーカーのスレッドで待つ関数を返す。
// ワーカーの work の中で呼ぶ。返した関数は、take_delay を 1 回呼ぶ。
[[nodiscard]] std::function<void()> wait_in_row_lock(ExchangePtr exchange);

// パスの変数 name の ID を読む。読めなければ、400 の invalid_parameter を返す。
// name がルートの変数にないと、std::out_of_range を投げる。
[[nodiscard]] std::variant<std::int64_t, http::Error> parse_path_id(
    const Exchange& exchange, const std::string& name);

// ワーカーでトランザクションを始めて work を動かし、値を返せば確定して、
// その値を then に渡す。work は、値か http::Error を
// std::variant<値, http::Error> で返す。Error なら、確定も then の呼び出しも
// せずに、そのエラーを応答にする。then は、応答か、次の待ちを返す。
template <typename Work, typename Then>
[[nodiscard]] Offload on_transaction(WorkerGroup group, Work work, Then then) {
  using Result = std::decay_t<std::invoke_result_t<Work&, db::Transaction&>>;
  return on_worker(
      group,
      [work = std::move(work)](db::Connection& connection) mutable {
        const auto transaction = connection.begin();
        Result result = std::invoke(work, *transaction);
        if (!std::holds_alternative<http::Error>(result)) {
          transaction->commit();
        }
        return result;
      },
      [then = std::move(then)](Result result) mutable -> Step {
        if (const auto* error = std::get_if<http::Error>(&result)) {
          return http::error_response(*error);
        }
        return std::invoke(then, std::get<0>(std::move(result)));
      });
}

}  // namespace ghost::server
