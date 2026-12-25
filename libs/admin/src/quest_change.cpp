#include "quest_change.hpp"

#include <limits>
#include <utility>

#include "date_time.hpp"

namespace ghost::admin {

std::optional<QuestInput> read_quest(http::JsonBody& body) {
  QuestInput input;
  const bool found = body.optional_nullable_object(
      "quest_in_progress", http::UnknownFields::kReject,
      [&input](http::JsonBody& fields) {
        const auto quest_id = fields.required_integer(
            "quest_id", 1, std::numeric_limits<std::int64_t>::max());
        input.fields =
            QuestFields{.quest_id = quest_id,
                        .started_at = fields.required_string("started_at")};
      });
  if (!found) {
    return std::nullopt;
  }
  return input;
}

std::variant<std::optional<QuestChange>, http::Error> to_quest_change(
    const std::optional<QuestInput>& input) {
  if (!input) {
    return std::optional<QuestChange>();
  }
  if (!input->fields) {
    return std::optional(QuestChange{.progress = std::nullopt});
  }
  auto started_at = parse_date_time("quest_in_progress: started_at",
                                    input->fields->started_at);
  if (auto* error = std::get_if<http::Error>(&started_at)) {
    return std::move(*error);
  }
  return std::optional(
      QuestChange{.progress = quest::Progress{
                      .quest_id = input->fields->quest_id,
                      .started_at = std::get<0>(started_at)}});
}

}  // namespace ghost::admin
