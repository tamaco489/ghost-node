#pragma once

#include <nlohmann/json.hpp>
#include <string>

#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/sim/injection.hpp"

namespace ghost::admin {

// 設定を変える処理と GET /admin/state が、同じ形で返すための組み立て。

// PUT /admin/clock の応答の形。動き方と時刻を、同じ時点の組で読む。
[[nodiscard]] nlohmann::json clock_json(const sim::AdjustableClock& clock);

// PUT /admin/faults の応答の形。target は settings の一覧にあるものにする。
// 一覧になければ例外を投げる。
// fail_next は残りの回数を読むだけで、減らさない。
[[nodiscard]] nlohmann::json fault_json(const sim::Injection& injection,
                                        const sim::InjectionSettings& settings,
                                        const std::string& target);

// PUT /admin/latency の応答の形。endpoint は settings の一覧にあるものにする。
// 一覧になければ例外を投げる。
// 件数に比例する遅延を使えないエンドポイントでは、per_unit_ms を null にする。
[[nodiscard]] nlohmann::json latency_json(
    const sim::Injection& injection, const sim::InjectionSettings& settings,
    const std::string& endpoint);

}  // namespace ghost::admin
