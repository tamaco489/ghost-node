#pragma once

#include "ghost/server/handler.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::admin {

// PUT /admin/random の処理を作る。
// random のすべての列を、受け取ったシードの初めからにする。
// random は、処理より長く生きている必要がある。
[[nodiscard]] server::Handler random_handler(sim::Random& random);

}  // namespace ghost::admin
