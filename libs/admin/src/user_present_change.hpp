#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/master/items.hpp"
#include "ghost/present/presents.hpp"

namespace ghost::admin {

// 本文の presents の 1 つ。中の値の組み合わせと日時は、まだ確かめていない。
struct PresentInput {
  std::string reward_type;
  std::optional<std::int64_t> item_id;
  std::int64_t quantity;
  std::optional<std::string> message;
  std::optional<std::string> created_at;
  std::optional<std::string> expires_at;
};

// body の presents を読む。なければ nullopt を返す。
// 誤りは body が覚えるので、値を使う前に body.finish() を呼ぶ。
[[nodiscard]] std::optional<std::vector<PresentInput>> read_presents(
    http::JsonBody& body);

// 値を確かめ、これから作るプレゼントにする。
// 誤りがあれば、400 の invalid_parameter を返す。
// マスターにないアイテムは、ここでは誤りにしない。
// ユーザーがいない 404 を先に返すため。
[[nodiscard]] std::variant<std::vector<present::NewPresent>, http::Error>
to_new_presents(const std::vector<PresentInput>& inputs,
                const master::Items& items);

}  // namespace ghost::admin
