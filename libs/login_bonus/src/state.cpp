#include "ghost/login_bonus/state.hpp"

#include <stdexcept>

namespace ghost::login_bonus {
namespace {

// db::Value は date を扱わないので、1970-01-01 からの日数の整数で受け渡す。
// PostgreSQL では、日付どうしの差も、日付に足す数も、日数の整数になる
// DOC: https://www.postgresql.org/docs/18/functions-datetime.html
std::optional<std::int32_t> to_day_count(
    const std::optional<std::chrono::sys_days>& date) {
  if (!date) {
    return std::nullopt;
  }
  return static_cast<std::int32_t>(date->time_since_epoch().count());
}

std::optional<std::chrono::sys_days> to_date(
    const std::optional<std::int32_t>& day_count) {
  if (!day_count) {
    return std::nullopt;
  }
  return std::chrono::sys_days{std::chrono::days{*day_count}};
}

}  // namespace

std::optional<std::int32_t> next_consecutive_days(const State& state,
                                                  std::chrono::sys_days today) {
  if (state.last_date && *state.last_date >= today) {
    return std::nullopt;
  }
  if (state.last_date != today - std::chrono::days{1}) {
    return 1;
  }
  // 外から設定できる日数は kMaxConsecutiveDays までなので、あふれない
  return state.consecutive_days + 1;
}

State read_state(db::Transaction& transaction, std::int64_t user_id) {
  const db::Result result = transaction.execute(
      "SELECT last_date - DATE '1970-01-01', consecutive_days "
      "FROM login_bonuses WHERE user_id = $1",
      {user_id});
  if (result.rows.empty()) {
    throw std::runtime_error(
        "ユーザーのログインボーナスの行が login_bonuses にない");
  }
  const db::Row& row = result.rows.at(0);
  return {.last_date = to_date(row.at(0).get_optional<std::int32_t>()),
          .consecutive_days = row.at(1).get<std::int32_t>()};
}

void write_state(db::Transaction& transaction, std::int64_t user_id,
                 const State& state) {
  const db::Result result = transaction.execute(
      "UPDATE login_bonuses SET last_date = DATE '1970-01-01' + $2, "
      "consecutive_days = $3 WHERE user_id = $1",
      {user_id, to_day_count(state.last_date), state.consecutive_days});
  if (result.affected_rows != 1) {
    throw std::runtime_error(
        "ユーザーのログインボーナスの行が login_bonuses にない");
  }
}

}  // namespace ghost::login_bonus
