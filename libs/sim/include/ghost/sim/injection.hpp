#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "ghost/sim/random.hpp"

namespace ghost::sim {

// 1 回に選ぶ遅延の上限。
// エンドポイントの遅延は、件数の分を足した合計もここで止める
inline constexpr std::chrono::milliseconds kMaxDelay{60000};
// 1 件あたりの遅延の上限
inline constexpr std::chrono::milliseconds kMaxDelayPerUnit{1000};

// エンドポイントの設定。率は 0〜1。
struct EndpointSettings {
  // 遅延を min_delay 以上 max_delay 以下から一様に選ぶ
  std::chrono::milliseconds min_delay{0};
  std::chrono::milliseconds max_delay{0};
  // 件数を掛けて、選んだ遅延に足す
  std::chrono::milliseconds delay_per_unit{0};
  // 応答を書かずに接続を閉じる率
  double reset_rate = 0.0;

  bool operator==(const EndpointSettings&) const = default;
};

// 呼び出し先の設定。率は 0〜1 で、2 つの合計も 1 まで。
struct TargetSettings {
  // 遅延を min_delay 以上 max_delay 以下から一様に選ぶ
  std::chrono::milliseconds min_delay{0};
  std::chrono::milliseconds max_delay{0};
  double error_rate = 0.0;
  double timeout_rate = 0.0;
};

// エンドポイントの既定値と上限。
struct EndpointSpec {
  EndpointSettings defaults{};
  // max_delay に指定できる上限。0〜kMaxDelay
  std::chrono::milliseconds delay_limit = kMaxDelay;
  // 件数に比例する分の上限。0〜kMaxDelay。
  // 値がなければ、delay_per_unit を指定できない
  std::optional<std::chrono::milliseconds> unit_delay_limit = std::nullopt;
};

// 呼び出し先の既定値と、タイムアウトの時間。
struct TargetSpec {
  TargetSettings defaults{};
  // 0 より長くする。
  // 値がなければ、タイムアウトは起きず、timeout_rate を指定できない
  std::optional<std::chrono::milliseconds> timeout = std::nullopt;
};

// 設定の変更。値のない項目は変えない。
struct EndpointChange {
  std::optional<std::chrono::milliseconds> min_delay = std::nullopt;
  std::optional<std::chrono::milliseconds> max_delay = std::nullopt;
  std::optional<std::chrono::milliseconds> delay_per_unit = std::nullopt;
  std::optional<double> reset_rate = std::nullopt;
};

struct TargetChange {
  std::optional<std::chrono::milliseconds> min_delay = std::nullopt;
  std::optional<std::chrono::milliseconds> max_delay = std::nullopt;
  std::optional<double> error_rate = std::nullopt;
  std::optional<double> timeout_rate = std::nullopt;
  // 次の何回を必ず失敗させるか。0 以上で、残りの回数を置き換える
  std::optional<std::int64_t> fail_next = std::nullopt;
};

enum class ChangeResult : std::uint8_t {
  kChanged,
  kUnknownName,
  kInvalidValue
};

// ある時点の、すべての設定。
struct InjectionSettings {
  std::map<std::string, EndpointSettings, std::less<>> endpoints;
  std::map<std::string, TargetSettings, std::less<>> targets;
};

struct EndpointDecision {
  std::chrono::milliseconds delay;
  // true なら、応答を書かずに接続を閉じる
  bool reset;
};

enum class CallResult : std::uint8_t { kSuccess, kError, kTimeout };

struct CallDecision {
  CallResult result;
  // 結果によらず、この長さを待つ
  std::chrono::milliseconds delay;
};

// 注入する遅延、失敗、切断を決める。
// 待つこと、接続を閉じること、数えることは呼ぶ側が行う。
// どの関数も、複数のスレッドから同時に呼べる。
//
// リクエストの始めに settings() を 1 回呼ぶ。
// そのリクエストの decide_* には、受け取った塊を最後まで渡す。
// 途中で設定が変わっても、新旧が混ざらない。
//
// fail_next の残りの回数だけは塊に入れず、すべてのリクエストで共有する。
// 変更のあとに決める N 回が対象になる。
// そのため、変更の前の塊を持つリクエストも、新しい回数を減らして失敗する。
class Injection {
 public:
  using EndpointSpecs = std::map<std::string, EndpointSpec, std::less<>>;
  using TargetSpecs = std::map<std::string, TargetSpec, std::less<>>;

  // random は参照を持ち続けるので、この Injection より長く生かす。
  // 既定値か上限が不正なら std::invalid_argument を投げる。
  Injection(Random& random, const EndpointSpecs& endpoints,
            const TargetSpecs& targets);

  // 今の設定の塊を返す。塊の中身は、あとから変わらない。
  [[nodiscard]] std::shared_ptr<const InjectionSettings> settings() const;

  // エンドポイントの既定値と上限。一覧になければ nullptr を返す。
  // 指す先は変わらず、この Injection が壊れるまで使える。
  [[nodiscard]] const EndpointSpec* find_endpoint(
      std::string_view endpoint) const;

  // 呼び出し先の既定値とタイムアウトの時間。一覧になければ nullptr を返す。
  // 指す先は変わらず、この Injection が壊れるまで使える。
  [[nodiscard]] const TargetSpec* find_target(std::string_view target) const;

  // 必ず失敗させる回数の残り。
  // target が一覧になければ std::invalid_argument を投げる。
  [[nodiscard]] std::int64_t fail_next(std::string_view target) const;

  // units は、遅延に比例させる件数。使わないエンドポイントでは 0 にする。
  // endpoint が一覧にないか、units が負なら std::invalid_argument を投げる。
  [[nodiscard]] EndpointDecision decide_endpoint(
      const InjectionSettings& settings, std::string_view endpoint,
      std::int64_t units);

  // 呼び出し先を 1 回呼ぶごとに、1 回呼ぶ。
  // target が一覧になければ std::invalid_argument を投げる。
  [[nodiscard]] CallDecision decide_call(const InjectionSettings& settings,
                                         std::string_view target);

  // 設定を変える。kChanged 以外を返したときは、何も変えていない。
  [[nodiscard]] ChangeResult change_endpoint(std::string_view endpoint,
                                             const EndpointChange& change);
  [[nodiscard]] ChangeResult change_target(std::string_view target,
                                           const TargetChange& change);

  // すべてのエンドポイントを既定値に戻す。呼び出し先は変えない。
  void restore_endpoints();
  // すべての呼び出し先を既定値に戻し、fail_next の残りを 0 にする。
  // エンドポイントは変えない。
  void restore_targets();

 private:
  struct Target {
    explicit Target(const TargetSpec& target_spec) : spec(target_spec) {}

    const TargetSpec spec;
    std::atomic<std::int64_t> fail_next = 0;
  };

  Random& random_;
  // 2 つの map は、作ったあとに要素を増減させないので、ロックなしで探せる
  const EndpointSpecs endpoints_;
  std::map<std::string, Target, std::less<>> targets_;
  // settings_ の差し替えと、fail_next の置き換えを守る。
  // 新しい塊を受け取ったリクエストから、古い fail_next が見えないようにする。
  // 減らすときは取らない
  mutable std::mutex mutex_;
  std::shared_ptr<const InjectionSettings> settings_;
};

}  // namespace ghost::sim
