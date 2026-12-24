#pragma once

#include "ghost/server/handler.hpp"

namespace ghost::app {

// サーバーが応答できることを返す。DB などのほかの部品の状態は見ない。
[[nodiscard]] server::Step health(const server::ExchangePtr& exchange);

}  // namespace ghost::app
