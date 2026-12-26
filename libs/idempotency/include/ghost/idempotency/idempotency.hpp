#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::idempotency {

// Idempotency-Key を付けた再送で、処理が二重に行われるのを防ぐ。次の順に使う。
//
// 1. register_key でキーを登録し、確定する。
//    前回の応答とエラーは、遅延を待たず、DB の障害も引かずに、すぐ返す
// 2. 登録できたら、DB の障害を 1 回引き、トランザクションの外で遅延を待つ
// 3. run_registered で本来の処理を行う。
//    引いた障害が失敗なら、その最初で Error を返す。
//    キーが消えるので、同じキーで再送できる
//
// 登録したら、必ず run_registered か release を呼ぶ。
// 2 で外部の呼び出しに失敗したときなど、本来の処理をしないことがある。
// そのときは、release でキーを消してからエラーを返す。
// どちらも呼ばないと、処理中のまま残る。
// サーバーを起動し直すか、clear を呼ぶまで、同じキーは 409 になる。
// 次のときも、同じように残る。
// - 1 の確定の結果が分からず、実際には確定していた
// - 2 の続きの処理が例外を投げた
//
// validate は、リクエストの中身を検査し、Idempotency-Key の値を返す。
//
//   return auth::on_authenticated_precheck(
//       server::WorkerGroup::kGeneral, exchange, clock, validate,
//       [exchange](db::Transaction& transaction,
//                  const auth::Authenticated& caller,
//                  const std::string& key) {
//         return idempotency::register_key(transaction, caller.user_id, key,
//                                          *exchange, caller.now);
//       },
//       [exchange](idempotency::Registration registration) -> server::Step {
//         if (auto* previous = std::get_if<http::Response>(&registration)) {
//           return std::move(*previous);
//         }
//         const auto fault = exchange->take_database_fault();
//         auto delay = fault.delay;
//         if (fault.result == sim::CallResult::kSuccess) {
//           delay += exchange->take_delay();
//         }
//         return server::Wait{
//             .delay = delay,
//             .next = [fault, attempt = std::get<idempotency::Attempt>(
//                                 registration)]() -> server::Step {
//               return server::on_worker(
//                   server::WorkerGroup::kGeneral,
//                   [fault, attempt](db::Connection& connection) {
//                     return idempotency::run_registered(
//                         connection, attempt,
//                         [fault](db::Transaction& transaction)
//                             -> std::variant<http::Response, http::Error> {
//                           if (fault.result != sim::CallResult::kSuccess) {
//                             return http::internal_error();
//                           }
//                           return buy_item(transaction);
//                         });
//                   },
//                   [](const std::variant<http::Response, http::Error>&
//                          result) -> server::Step {
//                     if (const auto* error =
//                             std::get_if<http::Error>(&result)) {
//                       return http::error_response(*error);
//                     }
//                     return std::get<http::Response>(result);
//                   });
//             }};
//       });

// 1 回の登録。
struct Attempt {
  std::int64_t user_id;
  std::string key;
  // 登録のたびに変わる番号。
  // 同じキーがあとで登録し直されても、自分の登録だけを変えるために使う
  std::int64_t attempt_id;
};

// 新しく登録できたか、同じリクエストの前回の応答。
using Registration = std::variant<Attempt, http::Response>;

// key を、処理中として登録する。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
// 登録できたら、本来の処理を始める前に確定する。
//
// キーはユーザーごとに分け、now から 24 時間覚える。
// now には sim::Clock の値を渡す。
// 24 時間たった記録は、新しい登録で置き換える。
// 処理中の記録は、24 時間たっても置き換えない。
// まだ動いている処理と重なるため。
//
// 次のときは、記録を変えずに Error を返す。
// - キーが 1〜64 文字の、空白を除く ASCII の印字文字ではない:
//   400 の invalid_parameter
// - 前回とメソッド、パス、本文のどれかが違う: 422 の idempotency_key_mismatch。
//   処理中でも、こちらを返す
// - 同じリクエストを処理している: 409 の idempotency_key_in_use
//
// 同じキーの登録、完了、削除が確定していなければ、確定するまで待つ。
[[nodiscard]] std::variant<Registration, http::Error> register_key(
    db::Transaction& transaction, std::int64_t user_id, const std::string& key,
    const server::Exchange& exchange, sim::Clock::TimePoint now);

// 本来の処理。渡されたトランザクションの中で SQL を流し、確定しない。
// 成功の応答は、http::json_response で作った 200〜299 にする。
// ヘッダーは保存しないので、付けられない。
using Work =
    std::function<std::variant<http::Response, http::Error>(db::Transaction&)>;

// work と応答の保存を、1 つのトランザクションで行って確定し、その応答を返す。
//
// work が Error を返すか、途中で例外が出たら、work の変更をすべて取り消す。
// 続けてキーを消し、同じ Error を返すか、同じ例外を投げる。
// 次のときも例外にする。
// - 登録が消えたか、別の登録に置き換わっていた。別の登録は変えない
// - work の応答が、200〜299 でないか、JSON でないか、ヘッダーがある
//
// 確定したかが分からない db::Error のときは、確定していなければキーを消す。
// 確定していれば記録が残り、再送には、保存した応答を返せる。
[[nodiscard]] std::variant<http::Response, http::Error> run_registered(
    db::Connection& connection, const Attempt& attempt, const Work& work);

// 自分の登録を消し、同じキーで再送できるようにする。
// 別のトランザクションで行い、確定する。
// 処理中でなくなっていれば、何も変えない。
//
// 消せなくても例外を投げず、理由をログに出す。
// 呼ぶ側が返すエラーを隠さないため。
void release(db::Connection& connection, const Attempt& attempt);

// 処理中の記録をすべて消して、確定する。
// サーバーの起動時に、受け付けを始める前に呼ぶ。
// 表がなければ、データの入れ方を案内する std::runtime_error を投げる。
void discard_unfinished(db::Connection& connection);

// 記録をすべて消す。処理中のものも消すので、その処理は取り消されて失敗する。
// 渡されたトランザクションの中で SQL を流すだけで、確定しない。
void clear(db::Transaction& transaction);

}  // namespace ghost::idempotency
