#pragma once

#include <cstdint>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/room/room.hpp"

namespace ghost::room {

http::Error already_in_room();

http::Response to_response(int status, const Room& room);

// user_id のユーザーが、どこかのルームにいるか。行はロックしない。
[[nodiscard]] bool is_in_room(db::Transaction& transaction,
                              std::int64_t user_id);

}  // namespace ghost::room
