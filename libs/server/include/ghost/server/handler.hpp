#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "ghost/http/request_parser.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/router/route_table.hpp"

namespace ghost::server {

// ワーカーの組。スレッドとキューを組ごとに分けるので、1 つの組がすべて
// 待っていても、ほかの組の処理は進む。
enum class WorkerGroup : std::uint8_t { kGeneral, kContention, kAdmin };

// 処理中のリクエスト。接続が先に閉じても、使っている間は残る。
struct Exchange {
  http::Request request;
  router::PathParameters parameters;
  // 合ったルートのパスの形
  std::string pattern;
};

// 続きの処理やワーカーで使うときは、参照ではなくコピーをキャプチャする。
using ExchangePtr = std::shared_ptr<const Exchange>;

class Step;

// 続きの処理。ループのスレッドで、多くても 1 回だけ呼ばれる。
using Next = std::function<Step()>;

// delay がたったあとに、next を呼ぶ。0 以下なら、タイマーを使わずに続ける。
struct Wait {
  std::chrono::steady_clock::duration delay;
  Next next;
};

// work をワーカーで 1 回だけ動かし、返った処理をループのスレッドで呼ぶ。
// ふつうは直接作らず、on_worker を使う。
struct Offload {
  WorkerGroup group;
  std::function<Next()> work;
};

// 処理が次にすること。応答を返せば、そのリクエストの処理は終わる。
//
// 応答を戻り値で返すので、二重には返せない。応答も、続きの処理も返さない道は、
// コンパイラーの警告で見つかる。
class Step {
 public:
  using Action = std::variant<http::Response, Wait, Offload>;

  // return に 3 つの型をそのまま書けるように、explicit にしない
  Step(http::Response response) : action(std::move(response)) {}
  Step(Wait wait) : action(std::move(wait)) {}
  Step(Offload offload) : action(std::move(offload)) {}

  Action action;
};

// ルートに登録する処理。ループのスレッドで呼ばれるので、中で待たない。
//
// 処理、work、続きの処理が例外を投げたときと、空の Next を返したときは、
// 500 の internal_error になる。例外の what() は、応答には入れず、ログに
// 出す。機密情報を入れない。
//
// 相手が切っても、処理は最後まで進み、応答だけが捨てられる。
//
//   Step get_item(const ExchangePtr& exchange) {
//     return on_worker(
//         WorkerGroup::kGeneral,
//         [exchange] { return find_item(exchange->parameters.at("id")); },
//         [](const Item& item) {
//           return http::json_response(200, item.name);
//         });
//   }
using Handler = std::function<Step(const ExchangePtr&)>;

// work をワーカーで動かし、その戻り値を then に渡す。then は、応答か、次の
// 待ちを返す。work は値を返す必要がある。
template <typename Work, typename Then>
[[nodiscard]] Offload on_worker(WorkerGroup group, Work work, Then then) {
  using Result = std::decay_t<std::invoke_result_t<Work&>>;
  return {.group = group,
          .work = [work = std::move(work),
                   then = std::move(then)]() mutable -> Next {
            // std::function に入れるため、コピーできない結果も共有して持つ
            auto result = std::make_shared<Result>(std::invoke(work));
            return [then = std::move(then),
                    result = std::move(result)]() mutable -> Step {
              return std::invoke(then, std::move(*result));
            };
          }};
}

}  // namespace ghost::server
