#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/request_parser.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/router/route_table.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::server {

// ワーカーの組。スレッドとキューを組ごとに分ける。
// 1 つの組がすべて待っていても、ほかの組の処理は進む。
enum class WorkerGroup : std::uint8_t { kGeneral, kContention, kAdmin };

// WorkerGroup の値の数。組を足したら、ここも変える。
inline constexpr std::size_t kWorkerGroupCount = 3;

// DB の障害を表す、注入の対象の名前。メトリクスの target にも使う。
inline constexpr std::string_view kDatabaseTarget = "database";

class EndpointInjection;

// 処理中のリクエスト。接続が先に閉じても、使っている間は残る。
struct Exchange {
  // このリクエストに選ばれた、注入する遅延を受け取る。待つのは呼んだ側。
  // ロックの外なら Wait に渡し、行ロックを持ったまま待つなら work の中で待つ。
  // 待たずに返すリクエストでは、呼ばなくてよい。
  //
  // units は、遅延に比例させる件数。使わないエンドポイントでは省略する。
  // 呼べるのは、1 件につき 1 回だけ。2 回目は std::logic_error を投げる。
  // units が負なら std::invalid_argument を投げる。
  // 管理用のポートと、サーバーを使わないテストでは、いつも 0 を返す。
  [[nodiscard]] std::chrono::milliseconds take_delay(
      std::int64_t units = 0) const;

  // このリクエストに掛ける、DB の障害を引く。
  // kSuccess でなければ、本来の処理をせずに 500 を返す。
  // 引いた失敗は、応答を返すときにサーバーが数える。
  //
  // ふつうは直接呼ばず、auth::on_authenticated_worker に任せる。
  // 直接呼ぶのは、auth::on_authenticated_precheck のあとだけ。
  // 本来の処理で DB を使うところまで進んだリクエストで呼ぶ。
  // 呼べるのは、1 件につき 1 回だけ。2 回目は std::logic_error を投げる。
  // 管理用のポートと、サーバーを使わないテストでは、いつも成功を返す。
  // その成功には、遅延がない。
  [[nodiscard]] sim::CallDecision take_database_fault() const;

  // 外部の呼び出し先 target (room_allocator など) を 1 回呼んだ結果を引く。
  // 待つのは呼んだ側で、ワーカーと接続を持たずに Wait に渡す。
  // 引いた失敗とタイムアウトは、サーバーが target ごとに数える。
  // 数えるのは、応答を返すとき。
  //
  // 呼べるのは、1 件につき target ごとに 1 回だけ。
  // 2 回目は std::logic_error を投げる。
  // 注入の一覧にない target なら std::invalid_argument を投げる。
  // DB は take_database_fault で引く。
  // 管理用のポートと、サーバーを使わないテストでは、いつも成功を返す。
  // その成功には、遅延がない。
  [[nodiscard]] sim::CallDecision take_call(std::string_view target) const;

  http::Request request;
  router::PathParameters parameters;
  // 合ったルートのパスの形
  std::string pattern;
  // サーバーが入れる。ハンドラーは、直接使わずに、上の関数を呼ぶ。
  // 注入しないリクエストでは nullptr
  std::shared_ptr<EndpointInjection> injection = nullptr;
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

// work を、そのワーカーの DB の接続を渡して 1 回だけ動かす。
// 返った処理は、ループのスレッドで呼ぶ。
// ふつうは直接作らず、on_worker を使う。
struct Offload {
  WorkerGroup group;
  std::function<Next(db::Connection&)> work;
};

// 待っている処理を起こす。どのスレッドからも呼べ、2 回目からは何もしない。
// Server を壊したあとに呼んでも、何もしない。
// 壊している間は、ワーカーの処理の中か、壊しているスレッドからだけ呼べる。
using Wake = std::function<void()>;

// ほかの処理が終わるのを、ワーカーも接続も持たずに待つ。
//
// start を、ループのスレッドで 1 回だけ呼び、Wake を渡す。
// start は、起こす側が見つけられる所に Wake を残して、すぐに戻る。
// 中で Wake を呼んでもよい。
// Wake が呼ばれると、ループのスレッドで next を呼ぶ。
//
// 期限はないので、起こす側は、失敗したときも必ず Wake を呼ぶ。
// 呼ばないと、応答が返らず、サーバーは止める期限まで終わらない。
struct Suspend {
  std::function<void(Wake)> start;
  Next next;
};

// 処理が次にすること。応答を返せば、そのリクエストの処理は終わる。
//
// 応答を戻り値で返すので、二重には返せない。
// 応答も、続きの処理も返さない道は、コンパイラーの警告で見つかる。
class Step {
 public:
  using Action = std::variant<http::Response, Wait, Offload, Suspend>;

  // return に 4 つの型をそのまま書けるように、explicit にしない
  Step(http::Response response) : action(std::move(response)) {}
  Step(Wait wait) : action(std::move(wait)) {}
  Step(Offload offload) : action(std::move(offload)) {}
  Step(Suspend suspend) : action(std::move(suspend)) {}

  Action action;
};

// ルートに登録する処理。ループのスレッドで呼ばれるので、中で待たない。
//
// 処理、work、続きの処理が例外を投げると、500 の internal_error になる。
// 空の Next を返したときも同じ。
// 例外の what() は、応答には入れず、ログに出す。機密情報を入れない。
//
// 相手が切っても、注入した切断に当たっても、処理は最後まで進む。
// 捨てられるのは、応答だけ。
//
// 注入する遅延は、次のように待つ。
//
//   Step get_item(const ExchangePtr& exchange) {
//     if (exchange->request.query.empty()) {
//       return http::Response{.status = 400};  // 待たない
//     }
//     return Wait{.delay = exchange->take_delay(),
//                 .next = [exchange] { return find_item(exchange); }};
//   }
//
// DB は、次のように使う。
//
//   Step get_item(const ExchangePtr& exchange) {
//     return on_worker(
//         WorkerGroup::kGeneral,
//         [exchange](db::Connection& connection) {
//           const auto transaction = connection.begin();
//           Item item = find_item(*transaction, exchange->parameters.at("id"));
//           transaction->commit();
//           return item;
//         },
//         [](const Item& item) {
//           return http::json_response(200, item.name);
//         });
//   }
using Handler = std::function<Step(const ExchangePtr&)>;

// work をワーカーで動かし、その戻り値を then に渡す。
// work は値を返す必要がある。then は、応答か、次の待ちを返す。
//
// work は、接続を使わないときも db::Connection& を受け取る。
// 接続と、そこで始めたトランザクションは、work の中だけで使い、外に残さない。
// work を抜けたあとは、同じ接続を次の処理が使う。
template <typename Work, typename Then>
[[nodiscard]] Offload on_worker(WorkerGroup group, Work work, Then then) {
  using Result = std::decay_t<std::invoke_result_t<Work&, db::Connection&>>;
  static_assert(
      !std::is_convertible_v<Result, std::shared_ptr<db::Transaction>>,
      "トランザクションは、work の中で終わらせる");
  return {.group = group,
          .work = [work = std::move(work), then = std::move(then)](
                      db::Connection& connection) mutable -> Next {
            // std::function に入れるため、コピーできない結果も共有して持つ
            auto result =
                std::make_shared<Result>(std::invoke(work, connection));
            return [then = std::move(then),
                    result = std::move(result)]() mutable -> Step {
              return std::invoke(then, std::move(*result));
            };
          }};
}

}  // namespace ghost::server
