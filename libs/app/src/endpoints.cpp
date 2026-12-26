#include "endpoints.hpp"

#include <chrono>
#include <string>

#include "ghost/room/room.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::app {

using std::chrono::milliseconds;

namespace {

// 行をロックしたまま待つ遅延の上限。
// ロックを待つ上限 (lock_timeout) は 5 秒。
// 16 本のワーカーが 1 つの行に並んでも、これに収まる長さにする
constexpr milliseconds kRowLockDelayLimit{200};

}  // namespace

sim::Injection::EndpointSpecs endpoint_specs() {
  return {
      // {} は、既定では何も注入しない。遅延の上限は sim::kMaxDelay
      {"GET /v1/health", {}},
      {"GET /v1/master/version", {}},
      {"GET /v1/master/items", {}},
      {"GET /v1/master/items/{item_id}", {}},
      {"GET /v1/master/quests", {}},
      {"GET /v1/notices", {}},
      {"GET /v1/events", {}},
      {"GET /v1/users/me", {}},
      // 後ろのページほど遅くする。件数にはページ番号を渡す
      {"GET /v1/users/me/histories",
       {.defaults = {.min_delay = milliseconds{5},
                     .max_delay = milliseconds{5},
                     .delay_per_unit = milliseconds{2}},
        .unit_delay_limit = milliseconds{500}}},
      {"GET /v1/users/me/inventory", {}},
      {"DELETE /v1/users/me/inventory/{item_uid}", {}},
      {"POST /v1/items/{item_uid}/use", {}},
      {"GET /v1/users/me/presents", {}},
      // 受け取る件数に比例させる
      {"POST /v1/presents/receive-all",
       {.defaults = {.delay_per_unit = milliseconds{5}},
        .unit_delay_limit = sim::kMaxDelay}},
      {"POST /v1/synthesis",
       {.defaults = {.min_delay = milliseconds{50},
                     .max_delay = milliseconds{150}}}},
      // 合成する回数に比例させる
      {"POST /v1/synthesis/bulk",
       {.defaults = {.delay_per_unit = milliseconds{30}},
        .unit_delay_limit = sim::kMaxDelay}},
      // キーを登録したあと、ジェムを使うトランザクションの前に待つ
      {"POST /v1/gacha/{gacha_id}/draws",
       {.defaults = {.min_delay = milliseconds{30},
                     .max_delay = milliseconds{100}}}},
      // その日の初回だけ待つ
      {"POST /v1/login-bonus",
       {.defaults = {.min_delay = milliseconds{80},
                     .max_delay = milliseconds{80}}}},
      {"GET /v1/users/me/quests", {}},
      {"POST /v1/quests/{quest_id}/start", {}},
      {"POST /v1/quests/{quest_id}/finish",
       {.defaults = {.min_delay = milliseconds{10},
                     .max_delay = milliseconds{30}}}},
      {"GET /v1/users/me/wallet", {}},
      {"GET /v1/users/me/stamina", {}},
      {"POST /v1/auth/token/refresh", {}},
      {"GET /v1/limited-items/{limited_item_id}", {}},
      // 在庫の行をロックしたまま待つ
      {"POST /v1/limited-items/{limited_item_id}/reservations",
       {.defaults = {.min_delay = milliseconds{10},
                     .max_delay = milliseconds{10}},
        .delay_limit = kRowLockDelayLimit}},
      // 在庫の行をロックしたまま待つ
      {"POST /v1/limited-items/{limited_item_id}/purchases",
       {.defaults = {.min_delay = milliseconds{20},
                     .max_delay = milliseconds{20}},
        .delay_limit = kRowLockDelayLimit}},
      {"GET /v1/guilds/{guild_id}", {}},
      // ギルドの行をロックしたまま待つ
      {"POST /v1/guilds/{guild_id}/join",
       {.defaults = {.min_delay = milliseconds{10},
                     .max_delay = milliseconds{10}},
        .delay_limit = kRowLockDelayLimit}},
      // ギルドの行をロックしたまま待つ。
      // 多数のユーザーが、共有のコインの 1 行を取り合う。
      // そのため、加入より短い既定にする
      {"POST /v1/guilds/{guild_id}/donations",
       {.defaults = {.min_delay = milliseconds{5},
                     .max_delay = milliseconds{5}},
        .delay_limit = kRowLockDelayLimit}},
      {"POST /v1/friends/requests", {}},
      {"GET /v1/raids/{raid_id}", {}},
      // レイドの行をロックしたまま待つ
      {"POST /v1/raids/{raid_id}/attacks",
       {.defaults = {.min_delay = milliseconds{5},
                     .max_delay = milliseconds{5}},
        .delay_limit = kRowLockDelayLimit}},
      // イベントの行をロックしたまま待つ
      {"POST /v1/rankings/{event_id}/scores",
       {.defaults = {.min_delay = milliseconds{3},
                     .max_delay = milliseconds{3}},
        .delay_limit = kRowLockDelayLimit}},
      // 集計し直す 1 件だけが待つ。キャッシュを返すときは引かない
      {"GET /v1/rankings/{event_id}",
       {.defaults = {.min_delay = milliseconds{300},
                     .max_delay = milliseconds{300}}}},
      {"GET /v1/rankings/{event_id}/me",
       {.defaults = {.min_delay = milliseconds{20},
                     .max_delay = milliseconds{50}}}},
      // 割り当ての遅延は、呼び出し先の room_allocator で待つ
      {"POST /v1/rooms", {}},
      {"GET /v1/rooms/{room_id}", {}},
      // ルームの行をロックしたまま待つ
      {"POST /v1/rooms/{room_id}/join",
       {.defaults = {.min_delay = milliseconds{5},
                     .max_delay = milliseconds{5}},
        .delay_limit = kRowLockDelayLimit}},
      // 決済代行の応答の時間は、target_specs の payment で決める
      {"POST /v1/shop/paid-currency/purchases", {}},
      // ストアの応答の時間は、target_specs の store で決める
      {"POST /v1/shop/receipts/verify", {}},
  };
}

sim::Injection::TargetSpecs target_specs() {
  return {
      // 決済代行。応答を 3 秒待って、タイムアウトにする
      {"payment",
       {.defaults = {.min_delay = milliseconds{200},
                     .max_delay = milliseconds{800},
                     .error_rate = 0.02,
                     .timeout_rate = 0.005},
        .timeout = milliseconds{3000}}},
      {"store",
       {.defaults = {.min_delay = milliseconds{300},
                     .max_delay = milliseconds{1500},
                     .error_rate = 0.01}}},
      // ルームの割り当て。トランザクションの外で、ループのタイマーで待つ
      {std::string(room::kAllocatorTarget),
       {.defaults = {.min_delay = milliseconds{100},
                     .max_delay = milliseconds{500}}}},
      {std::string(server::kDatabaseTarget), {}},
  };
}

}  // namespace ghost::app
