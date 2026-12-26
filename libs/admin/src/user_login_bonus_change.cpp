#include "user_login_bonus_change.hpp"

#include <utility>

#include "date_time.hpp"

namespace ghost::admin {
namespace {

constexpr std::int64_t kMaxConsecutiveDays = 1'000'000'000;

constexpr auto kDateName = "last_login_bonus_date";
constexpr auto kDaysName = "login_bonus_consecutive_days";

}  // namespace

LoginBonusInput read_login_bonus(http::JsonBody& body) {
  return {.has_date = body.contains(kDateName),
          .date = body.optional_nullable_string(kDateName),
          .consecutive_days =
              body.optional_integer(kDaysName, 0, kMaxConsecutiveDays)};
}

std::variant<std::optional<LoginBonusChange>, http::Error>
to_login_bonus_change(const LoginBonusInput& input) {
  if (!input.has_date && !input.consecutive_days) {
    return std::optional<LoginBonusChange>();
  }
  LoginBonusChange change{.changes_date = input.has_date,
                          .last_date = std::nullopt,
                          .consecutive_days = std::nullopt};
  if (input.date) {
    auto date = parse_date(kDateName, *input.date);
    if (auto* error = std::get_if<http::Error>(&date)) {
      return std::move(*error);
    }
    change.last_date = std::get<std::chrono::sys_days>(date);
  }
  // 日数を書かなければ、日付があるかで決める
  change.consecutive_days = change.last_date ? 1 : 0;
  if (input.consecutive_days) {
    change.consecutive_days =
        static_cast<std::int32_t>(*input.consecutive_days);
  }
  return std::optional(change);
}

std::variant<login_bonus::State, http::Error> change_login_bonus(
    const login_bonus::State& state, const LoginBonusChange& change) {
  const login_bonus::State changed{
      .last_date = change.changes_date ? change.last_date : state.last_date,
      .consecutive_days =
          change.consecutive_days.value_or(state.consecutive_days)};
  if (changed.last_date && changed.consecutive_days == 0) {
    return http::invalid_parameter(
        "login_bonus_consecutive_days must be at least 1 if "
        "last_login_bonus_date is not null");
  }
  return changed;
}

}  // namespace ghost::admin
