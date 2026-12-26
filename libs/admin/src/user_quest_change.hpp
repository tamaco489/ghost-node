#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"
#include "ghost/quest/progress.hpp"

namespace ghost::admin {

// 本文の quest_in_progress に書かれたクエスト。日時は、まだ確かめていない。
struct QuestFields {
  std::int64_t quest_id;
  std::string started_at;
};

// 本文の quest_in_progress。
struct QuestInput {
  // null なら nullopt
  std::optional<QuestFields> fields;
};

// 進行中のクエストの置き換え。
struct QuestChange {
  // nullopt なら、進行中のクエストを消す
  std::optional<quest::Progress> progress;
};

// body の quest_in_progress を読む。なければ nullopt を返す。
// 誤りは body が覚えるので、値を使う前に body.finish() を呼ぶ。
[[nodiscard]] std::optional<QuestInput> read_quest(http::JsonBody& body);

// 日時を確かめ、置き換える値にする。input がなければ nullopt を返す。
// 誤りがあれば、400 の invalid_parameter を返す。
// マスターにないクエストは、ここでは誤りにしない。
// ユーザーがいない 404 を先に返すため。
[[nodiscard]] std::variant<std::optional<QuestChange>, http::Error>
to_quest_change(const std::optional<QuestInput>& input);

}  // namespace ghost::admin
