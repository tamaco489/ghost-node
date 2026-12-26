#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ghost/db/connection.hpp"

namespace ghost::test_support {

// count 本のスレッドが、それぞれ接続し、開始をそろえて work を動かす。
// 接続先は connect() と同じ。
// work には、接続と、0 から始まるスレッドの番号を渡す。
// 接続か work の例外は、その文章をそのスレッドの結果にする。
// 接続に失敗したスレッドでは、work を呼ばない。
// すべてのスレッドが終わってから、番号の順に並べた結果を返す。
[[nodiscard]] std::vector<std::string> run_concurrently(
    std::int64_t count,
    const std::function<std::string(db::Connection&, std::int64_t)>& work);

}  // namespace ghost::test_support
