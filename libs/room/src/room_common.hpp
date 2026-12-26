#pragma once

#include "ghost/http/error.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/room/room.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::room {

http::Error already_in_room();

http::Response to_response(int status, const Room& room);

// 注入したエンドポイントの遅延を、ループのタイマーで待ってから応答する。
server::Step respond_after_delay(const server::ExchangePtr& exchange,
                                 http::Response response);

}  // namespace ghost::room
