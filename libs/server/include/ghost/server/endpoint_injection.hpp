#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ghost/sim/injection.hpp"

namespace ghost::server {

// 失敗かタイムアウトになった、呼び出し先の 1 回の呼び出し。
struct FailedCall {
  std::string target;
  // kError か kTimeout
  sim::CallResult result;

  bool operator==(const FailedCall&) const = default;
};

// 1 件のリクエストに掛ける遅延と切断と、呼び出し先 (DB を含む) の障害。
//
// 遅延と切断は 1 回の呼び出しで両方引くので、先に要ったときに引き、切断の結果を
// 覚えておく。リクエストの処理は、ループとワーカーの間をキューで渡されながら
// 1 か所ずつ進むので、ロックは要らない。
class EndpointInjection {
 public:
  // 今の設定を受け取り、最後まで使う。injection は、これより長く生かす。
  EndpointInjection(sim::Injection& injection, std::string endpoint);

  // Exchange::take_delay の説明を参照。
  [[nodiscard]] std::chrono::milliseconds take_delay(std::int64_t units);

  // 応答を書かずに接続を閉じるか。まだ引いていなければ、ここで引く。
  [[nodiscard]] bool is_reset();

  // Exchange::take_database_fault の説明を参照。
  [[nodiscard]] sim::CallDecision take_database_fault();

  // Exchange::take_call の説明を参照。
  [[nodiscard]] sim::CallDecision take_call(std::string_view target);

  // DB の失敗を引いたか。引いていなければ false を返し、ここでは引かない。
  [[nodiscard]] bool has_database_error() const;

  // 引いた呼び出しのうち、失敗かタイムアウトになったもの。引いた順に並ぶ。
  // ここでは引かない。
  [[nodiscard]] const std::vector<FailedCall>& failed_calls() const {
    return failed_calls_;
  }

 private:
  sim::EndpointDecision decide(std::int64_t units);

  sim::Injection& injection_;
  const std::shared_ptr<const sim::InjectionSettings> settings_;
  const std::string endpoint_;
  // 引いたあとだけ、値がある
  std::optional<bool> reset_;
  // 引いた呼び出し先の名前
  std::set<std::string, std::less<>> called_;
  std::vector<FailedCall> failed_calls_;
};

}  // namespace ghost::server
