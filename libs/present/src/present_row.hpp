#pragma once

#include <cstdint>

#include "ghost/db/connection.hpp"
#include "ghost/present/presents.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::present {

// 並んだ列から作る。次の順に並んでいること。
// id、reward_type、item_id、quantity、message、created_at、expires_at
[[nodiscard]] Present to_present(const db::Row& row);

// user_id のユーザーの、受け取っていなくて期限が切れていないプレゼントの件数。
// now の時刻に期限が切れるものは数えない。
[[nodiscard]] std::int64_t count_unexpired(db::Transaction& transaction,
                                           std::int64_t user_id,
                                           sim::Clock::TimePoint now);

}  // namespace ghost::present
