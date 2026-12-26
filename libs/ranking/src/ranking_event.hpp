#pragma once

#include <cstdint>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/master/events.hpp"

namespace ghost::ranking {

// 種類が ranking のイベントを探す。なければ 404 を返す。
// イベントはマスターから探し、DB は使わない。
// validate で呼ぶので、404 では DB の障害を引かない。
[[nodiscard]] std::variant<const master::Event*, http::Error> find_event(
    const master::Events& events, std::int64_t id);

}  // namespace ghost::ranking
