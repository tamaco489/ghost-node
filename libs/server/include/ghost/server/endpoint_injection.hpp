#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "ghost/sim/injection.hpp"

namespace ghost::server {

// 1 件のリクエストに掛ける遅延と切断と、DB の障害。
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

  // DB の失敗を引いたか。引いていなければ false を返し、ここでは引かない。
  [[nodiscard]] bool has_database_error() const;

 private:
  sim::EndpointDecision decide(std::int64_t units);

  sim::Injection& injection_;
  const std::shared_ptr<const sim::InjectionSettings> settings_;
  const std::string endpoint_;
  // 引いたあとだけ、値がある
  std::optional<bool> reset_;
  std::optional<sim::CallResult> database_;
};

}  // namespace ghost::server
