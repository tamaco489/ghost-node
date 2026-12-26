#pragma once

#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::quest {

// パスの quest_id のクエストを、マスターから探す。DB は使わない。
// 1 以上の整数でなければ、400 の invalid_parameter を返す。
// クエストがなければ、404 の quest_not_found を返す。
// 指す先は、quests を壊すまで変わらない。
[[nodiscard]] std::variant<const master::Quest*, http::Error> find_quest(
  const server::Exchange& exchange,
  const master::Quests& quests
);

}  // namespace ghost::quest
