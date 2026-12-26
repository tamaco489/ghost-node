#pragma once

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::test_support {

// 応答が出るまで、呼んだスレッドで処理を進める。
// 遅延は待たない。ワーカーの処理には connection を渡す。
// Suspend は進められないので、std::logic_error を投げる。
[[nodiscard]] http::Response run_steps(server::Step step,
                                       db::Connection& connection);

}  // namespace ghost::test_support
