#pragma once

#include <cstdint>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/master/events.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::ranking {

// パスの event_id を読む。1 以上の整数でなければ、400 を返す。
[[nodiscard]] std::variant<std::int64_t, http::Error> parse_event_id(
    const server::Exchange& exchange);

// 種類が ranking のイベント。なければ nullptr
[[nodiscard]] const master::Event* find_ranking_event(
    const master::Events& events, std::int64_t id);

[[nodiscard]] http::Error event_not_found(std::int64_t id);

}  // namespace ghost::ranking
