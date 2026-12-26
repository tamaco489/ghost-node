#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "support/http_client.hpp"

namespace ghost::scenario {

// 同時に送って、合計、上限、二重の処理を確かめるテストを繰り返す回数。
// 競合は、1 回では起きないことがある
inline constexpr int kConcurrentRounds = 10;

// 1 回に同時に送れる件数の上限。サーバーの接続の数と、テストの fd の数の上限を
// 超えないようにする
inline constexpr std::size_t kMaxConcurrentRequests = 500;

// 送り先のポート。
enum class Port : std::uint8_t { kLoad, kAdmin };

// 送り先を選んだリクエスト。負荷用と管理用に、同時に送るときに使う。
struct PortRequest {
  Port port;
  HttpRequest request;
};

// 1 件の結果。
// 応答を受け取れなければ、response の status は 0 で、failure に理由が入る。
// 使い回した接続がつなぎ直したときは、応答があっても failure が入る。
struct SendResult {
  HttpResponse response;
  std::string failure;
};

// 結果を、"200" や "409 guild_full" の形にする。400 以上なら、本文の code を
// 付ける。応答を受け取れなければ、その理由を返す。
[[nodiscard]] std::string outcome_of(const HttpResponse& response);
[[nodiscard]] std::string outcome_of(const SendResult& result);

// outcome_of の値ごとの件数。
using OutcomeCounts = std::map<std::string, int>;
[[nodiscard]] OutcomeCounts count_outcomes(
    const std::vector<SendResult>& results);

// 同時に送るのを繰り返すテストで、回をまたいで接続を使い回す。
// 毎回開くと、閉じた接続が TIME_WAIT で残り、送信元のポートを使い切る。
// 負荷用のポートにだけ使える。ConcurrentRequests より先に作り、あとに壊す。
// 同時に 2 つの ConcurrentRequests に渡さない。
//
// 使い回した接続が切れて libcurl がつなぎ直すと、その件は失敗にする。
// libcurl は同じリクエストを送り直すので、切断と二重の処理が見えなくなるため。
// 次の回までに、サーバーが接続を閉じるテストでは使わない。
// Connection: close の応答、期限切れ、再起動が当たる。
class KeptConnections {
 private:
  friend class ConcurrentRequests;
  // 送る順の番号ごとに 1 本。まだ開いていなければ空
  std::vector<std::optional<HttpClient>> clients_;
};

// requests のそれぞれを、1 件に 1 つのスレッドと接続で、同時に送り始める。
// KeptConnections を渡さなければ、毎回新しい接続を開く。
// HttpRequest の列は、すべて負荷用のポートに送る。
// 送っている間に別の操作をするテストで使う。待つだけなら send_together を使う。
//
// 壊すときに、すべての応答を待つ。行のロックで待たせているときは、先にロックを
// 放す。放さないと、サーバーが待つのをやめるまで終わらない。
class ConcurrentRequests {
 public:
  // kMaxConcurrentRequests を超える件数を渡すと、送らずに例外を投げる。
  explicit ConcurrentRequests(std::vector<HttpRequest> requests);
  explicit ConcurrentRequests(std::vector<PortRequest> requests);
  ConcurrentRequests(std::vector<HttpRequest> requests,
                     KeptConnections& connections);

  // 応答を受け取り終えた件数。受け取れなかったものも数える。
  [[nodiscard]] std::size_t completed() const { return completed_; }
  [[nodiscard]] bool done() const { return completed_ == results_.size(); }

  // すべての応答を待ち、送った順の結果を返す。一時オブジェクトからは呼べない。
  // 返した参照が、すぐに無効になるため
  const std::vector<SendResult>& wait() &;

 private:
  // connections が nullptr なら、接続を使い回さない
  ConcurrentRequests(std::vector<PortRequest> requests,
                     KeptConnections* connections);

  std::vector<PortRequest> requests_;
  std::vector<SendResult> results_;
  std::latch ready_;
  std::atomic<std::size_t> completed_ = 0;
  // スレッドがほかのメンバーを使うので、先に壊れるように最後に置く
  std::vector<std::jthread> threads_;
};

// requests を同時に送り、すべての応答を待って、送った順の結果を返す。
[[nodiscard]] std::vector<SendResult> send_together(
    std::vector<HttpRequest> requests);
[[nodiscard]] std::vector<SendResult> send_together(
    std::vector<PortRequest> requests);
[[nodiscard]] std::vector<SendResult> send_together(
    std::vector<HttpRequest> requests, KeptConnections& connections);

}  // namespace ghost::scenario
