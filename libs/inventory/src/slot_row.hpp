#pragma once

#include "ghost/db/connection.hpp"
#include "ghost/inventory/slots.hpp"

namespace ghost::inventory {

// item_uid、item_id、quantity、acquired_at の順に並んだ列から作る。
[[nodiscard]] Slot to_slot(const db::Row& row);

}  // namespace ghost::inventory
