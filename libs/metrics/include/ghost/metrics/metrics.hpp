#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <tuple>

namespace ghost::metrics {

enum class FaultKind : std::uint8_t { kError, kTimeout, kReset };

// 接続の数。ソケットを扱う側が数えた値を、文字列にするときに渡す。
struct ConnectionCounts {
  // 今開いている数
  std::uint64_t open = 0;
  // 受け付けた累計
  std::uint64_t accepted = 0;
  // 上限を超え、受けてすぐ閉じた累計
  std::uint64_t rejected = 0;
};

// リクエストと注入した失敗を数え、Prometheus のテキスト形式にする。
// 同期を持たないので、1 本のスレッドだけから使う。
//
// endpoint と target の種類だけ系列が増え、消えない。
// リクエストの値など、際限なく増えるものを入れない。
class Metrics {
 public:
  // 1 件のリクエストを数える。
  // method は、GET、POST、PUT、DELETE のほかを other にまとめる。
  // endpoint は、照合したパスの形 (/items/{id} など) か unmatched。
  // status は、応答を書き終える前に切れたら 499。
  // duration は、最初のバイトを読んでから応答を書き終えるまでの 0 以上の長さ。
  // 続けて届いたリクエストは、前の応答を書き終えたあとから測る。
  void count_request(
    std::string_view method,
    std::string_view endpoint,
    int status,
    std::chrono::steady_clock::duration duration
  );

  // 注入した 1 件の失敗を数える。target は、注入した場所の決まった名前。
  void count_fault(std::string_view target, FaultKind kind);

  // すべての値をテキスト形式 (version=0.0.4) にする。
  // 同じ値なら、数えた順番によらず同じ文字列になる。
  [[nodiscard]] std::string to_text(const ConnectionCounts& connections) const;

 private:
  // 有限の区切りの数と、+Inf の 1 つ
  static constexpr std::size_t kBucketCount = 21;

  struct Requests {
    // 区切りごとの件数。累積にするのは、文字列にするとき
    std::array<std::uint64_t, kBucketCount> buckets{};
    // 整数で足すので、桁落ちしない。合計で約 292 年まで入る
    std::chrono::nanoseconds sum{0};
  };

  // to_text の一部。呼ぶ順番が、出力の順番になる。
  void append_request_counts(std::string& text) const;
  void append_request_durations(std::string& text) const;
  void append_faults(std::string& text) const;

  // std::less<> にして、std::string を作らずに std::string_view で探す

  // method、endpoint、status の組
  using RequestMap =
    std::map<std::tuple<std::string, std::string, int>, Requests, std::less<>>;
  // target、kind の組
  using FaultMap =
    std::map<std::tuple<std::string, FaultKind>, std::uint64_t, std::less<>>;

  RequestMap requests_;
  FaultMap faults_;
};

}  // namespace ghost::metrics
