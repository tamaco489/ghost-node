#pragma once

#include <cstdint>
#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <variant>

#include "ghost/db/connection.hpp"
#include "ghost/http/error.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::raid {

// 1 回の攻撃で与えるダメージの範囲。
inline constexpr std::int64_t kMinDamage = 1;
inline constexpr std::int64_t kMaxDamage = 100'000;

// 管理 API で設定できる最大 HP の上限。
inline constexpr std::int64_t kMaxHpLimit = 1'000'000'000'000'000;

// レイドの現在の値。
struct Raid {
  std::int64_t id;
  std::string name;
  std::int64_t max_hp;
  std::int64_t current_hp;
  // active か defeated。残り HP が 0 のときだけ defeated
  std::string status;
  // 討伐されていなければ nullopt
  std::optional<sim::Clock::TimePoint> defeated_at;
  // 最後の一撃を与えたユーザー。
  // 討伐されていないか、管理 API で残り HP を 0 にしたときは nullopt
  std::optional<std::int64_t> defeated_by_user_id;
};

// 応答の本文にする。
[[nodiscard]] nlohmann::json to_json(const Raid& raid);

// 攻撃の結果。
struct AttackResult {
  std::int64_t raid_id;
  // 実際に減らした HP。残り HP を超えた分は含まない
  std::int64_t damage_dealt;
  std::int64_t current_hp;
  // この攻撃で討伐したか
  bool defeated;
};

// どの関数も、渡されたトランザクションの中で SQL を流すだけで、確定しない。
// DB の失敗では ghost::db::Error を、そのまま投げる。

// user_id のユーザーが、レイドに damage のダメージを与える。
//
// レイドの行をロックし、トランザクションが終わるまで持つ。
// ロックを取った直後に wait_in_lock を 1 回だけ呼び、
// 戻ってから clock を 1 回だけ読む。
// 討伐済みで断るときも呼ぶ。damage の範囲は、呼ぶ側で確かめる。
//
// 残り HP を超えるダメージは、残り HP に切り捨てる。
// 実際に減らした値を raid_attacks に 1 行足す。
// 残り HP が 0 になったら、このユーザーと時刻を討伐の記録にする。
// ユーザーの行はロックしない。
//
// 次のときは、何も変えずに Error を返す。
// - レイドがない: 404 の raid_not_found。wait_in_lock を呼ばない
// - すでに討伐済み: 409 の raid_defeated
[[nodiscard]] std::variant<AttackResult, http::Error> attack(
  db::Transaction& transaction,
  std::int64_t id,
  std::int64_t user_id,
  std::int64_t damage,
  const sim::Clock& clock,
  const std::function<void()>& wait_in_lock
);

// 管理 API で設定する HP。max_hp は 1 以上、current_hp は 0 以上 max_hp 以下。
struct HpChange {
  std::int64_t max_hp;
  std::int64_t current_hp;
};

// レイドの行をロックしてから、攻撃の記録を消し、別の文で HP を変える。
// 1 つの文にまとめると、処理中の攻撃の記録が残りうる。変えたあとの値を返す。
//
// 残り HP が 1 以上なら active にして討伐の記録を消す。
// 0 なら、討伐者なしの defeated にし、討伐の日時を now にする。
//
// レイドがなければ、何も変えずに 404 の raid_not_found を返す。
[[nodiscard]] std::variant<Raid, http::Error> change_hp(
  db::Transaction& transaction,
  std::int64_t id,
  const HpChange& change,
  sim::Clock::TimePoint now
);

// すべてのレイドの両方の HP を最大 HP の初期値に戻し、攻撃と討伐の記録を消す。
void restore_raids(db::Transaction& transaction);

// GET /v1/raids/{raid_id} の処理。
// トークンのユーザーに、レイドの現在の値を返す。行はロックしない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler status_handler(const sim::Clock& clock);
server::Handler status_handler(const sim::Clock&& clock) = delete;

// POST /v1/raids/{raid_id}/attacks の処理。
// トークンのユーザーが、本文の damage のダメージを与える。
// 注入した遅延は、レイドの行をロックしたまま、競合用のワーカーで待つ。
// 200 と 409 で待ち、400、401、404 では待たない。
//
// clock は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler attack_handler(const sim::Clock& clock);
server::Handler attack_handler(const sim::Clock&& clock) = delete;

}  // namespace ghost::raid
