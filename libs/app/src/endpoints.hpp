#pragma once

#include "ghost/sim/injection.hpp"

namespace ghost::app {

// 負荷用のすべてのエンドポイントと、注入する遅延と切断の既定値と上限。
// 名前は、メソッド、半角スペース、ルートに登録したパスの形をつなげたもの。
[[nodiscard]] sim::Injection::EndpointSpecs endpoint_specs();

// 失敗を注入する呼び出し先と、その遅延と率の既定値。
[[nodiscard]] sim::Injection::TargetSpecs target_specs();

}  // namespace ghost::app
