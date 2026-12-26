#include <pthread.h>

#include <csignal>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

#include "endpoints.hpp"
#include "ghost/admin/clock_handler.hpp"
#include "ghost/admin/fault_handler.hpp"
#include "ghost/admin/latency_handler.hpp"
#include "ghost/admin/limited_item_handler.hpp"
#include "ghost/admin/metrics_handler.hpp"
#include "ghost/admin/raid_handler.hpp"
#include "ghost/admin/random_handler.hpp"
#include "ghost/admin/reset_handler.hpp"
#include "ghost/admin/settings_handler.hpp"
#include "ghost/admin/token_list_handler.hpp"
#include "ghost/admin/user_handler.hpp"
#include "ghost/auth/token_refresh_handler.hpp"
#include "ghost/db/connection.hpp"
#include "ghost/db/environment.hpp"
#include "ghost/friend/friend_request.hpp"
#include "ghost/gacha/draw.hpp"
#include "ghost/guild/guild.hpp"
#include "ghost/history/history_list.hpp"
#include "ghost/idempotency/idempotency.hpp"
#include "ghost/inventory/discard.hpp"
#include "ghost/inventory/inventory_list.hpp"
#include "ghost/item_use/use_item.hpp"
#include "ghost/limited_item/purchase.hpp"
#include "ghost/limited_item/reservation.hpp"
#include "ghost/limited_item/status.hpp"
#include "ghost/login_bonus/receive.hpp"
#include "ghost/master/events.hpp"
#include "ghost/master/gachas.hpp"
#include "ghost/master/items.hpp"
#include "ghost/master/login_bonus_rewards.hpp"
#include "ghost/master/quests.hpp"
#include "ghost/master/recipes.hpp"
#include "ghost/master/version.hpp"
#include "ghost/metrics/metrics.hpp"
#include "ghost/notice/notices.hpp"
#include "ghost/present/present_list.hpp"
#include "ghost/present/receive_all.hpp"
#include "ghost/quest/finish.hpp"
#include "ghost/quest/progress_list.hpp"
#include "ghost/quest/start.hpp"
#include "ghost/raid/raid.hpp"
#include "ghost/ranking/scores.hpp"
#include "ghost/ranking/top.hpp"
#include "ghost/ranking/top_cache.hpp"
#include "ghost/room/room.hpp"
#include "ghost/server/server.hpp"
#include "ghost/shop/paid_currency_handler.hpp"
#include "ghost/shop/products.hpp"
#include "ghost/shop/receipt_handler.hpp"
#include "ghost/sim/adjustable_clock.hpp"
#include "ghost/sim/clock.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"
#include "ghost/synthesis/synthesize.hpp"
#include "ghost/user/profile.hpp"
#include "ghost/user/stamina_handler.hpp"
#include "ghost/wallet/balance_handler.hpp"
#include "health.hpp"

namespace {

// 止めるシグナルをブロックする。このあとで作るスレッドにも引き継がれるので、
// スレッドを作る前に呼ぶ。
//
// コンテナの PID 1 には、ハンドラーのないシグナルが届かない。ブロックして
// あれば保留になり、sigwait で受け取れる。
// DOC: https://man7.org/linux/man-pages/man7/pid_namespaces.7.html
sigset_t block_stop_signals() {
  sigset_t signals;
  sigemptyset(&signals);
  sigaddset(&signals, SIGTERM);
  sigaddset(&signals, SIGINT);
  if (const int error = pthread_sigmask(SIG_BLOCK, &signals, nullptr)) {
    throw std::system_error(error, std::system_category(), "pthread_sigmask");
  }
  return signals;
}

// 止めるシグナルが届くまで server を動かし、終了コードを返す。
// DOC: https://pubs.opengroup.org/onlinepubs/9799919799/functions/sigwait.html
int run_until_signal(ghost::server::Server& server, const sigset_t& signals) {
  std::jthread waiter([&server, &signals] {
    int signal = 0;
    sigwait(&signals, &signal);
    server.request_stop();
  });
  int code = EXIT_SUCCESS;
  try {
    server.run();
  } catch (const std::exception& error) {
    std::cerr << "サーバーが止まった: " << error.what() << '\n';
    code = EXIT_FAILURE;
  }
  // シグナルが届く前に run が終わったときも、waiter を終わらせる。
  // ブロックしているので、プロセスは落ちず、sigwait が受け取る
  // NOLINTNEXTLINE(bugprone-bad-signal-to-kill-thread)
  pthread_kill(waiter.native_handle(), SIGTERM);
  return code;
}

// 起動のときに読むマスター。
struct Master {
  ghost::master::Version version;
  ghost::master::Items items;
  ghost::master::Quests quests;
  ghost::master::Recipes recipes;
  ghost::master::Events events;
  ghost::master::Gachas gachas;
  ghost::master::LoginBonusRewards login_bonus_rewards;
  ghost::notice::Notices notices;
  ghost::shop::Products products;
};

// ワーカーの接続とは別の接続で読み、読み終えたら閉じる。
Master load_master(const ghost::db::ConnectionOptions& database) {
  const auto connection = ghost::db::connect(database);
  ghost::master::Version version(*connection);
  ghost::master::Items items(*connection);
  ghost::master::Quests quests(*connection);
  ghost::master::Recipes recipes(*connection);
  ghost::master::Events events(*connection);
  ghost::master::Gachas gachas(*connection);
  ghost::master::LoginBonusRewards login_bonus_rewards(*connection);
  ghost::notice::Notices notices(*connection);
  ghost::shop::Products products(*connection);
  return {.version = std::move(version),
          .items = std::move(items),
          .quests = std::move(quests),
          .recipes = std::move(recipes),
          .events = std::move(events),
          .gachas = std::move(gachas),
          .login_bonus_rewards = std::move(login_bonus_rewards),
          .notices = std::move(notices),
          .products = std::move(products)};
}

// 負荷用のルート。
// 処理が引数を参照し続けるので、引数は、サーバーより長く生かす。
ghost::server::Server::Router load_routes(
    const Master& master, const ghost::sim::Clock& clock,
    ghost::sim::Random& random, ghost::ranking::TopCache& ranking_cache) {
  ghost::server::Server::Router load;
  load.add("GET", "/v1/health", ghost::app::health);
  load.add("GET", "/v1/master/version",
           ghost::master::version_handler(master.version));
  load.add("GET", "/v1/master/items",
           ghost::master::item_list_handler(master.items, master.version));
  load.add("GET", "/v1/master/items/{item_id}",
           ghost::master::item_handler(master.items));
  load.add("GET", "/v1/master/quests",
           ghost::master::quest_list_handler(master.quests));
  load.add("GET", "/v1/notices",
           ghost::notice::notice_list_handler(master.notices, clock));
  load.add("GET", "/v1/events",
           ghost::master::event_list_handler(master.events, clock));
  load.add("GET", "/v1/users/me", ghost::user::profile_handler(clock));
  load.add("GET", "/v1/users/me/histories",
           ghost::history::history_list_handler(clock));
  load.add("GET", "/v1/users/me/inventory",
           ghost::inventory::inventory_list_handler(clock, master.items));
  load.add("DELETE", "/v1/users/me/inventory/{item_uid}",
           ghost::inventory::discard_handler(clock));
  load.add("POST", "/v1/items/{item_uid}/use",
           ghost::item_use::use_item_handler(master.items, clock));
  load.add("GET", "/v1/users/me/presents",
           ghost::present::present_list_handler(clock));
  load.add("POST", "/v1/presents/receive-all",
           ghost::present::receive_all_handler(master.items, clock));
  load.add("POST", "/v1/synthesis",
           ghost::synthesis::synthesis_handler(master.recipes, master.items,
                                               clock, random));
  load.add("POST", "/v1/synthesis/bulk",
           ghost::synthesis::bulk_synthesis_handler(
               master.recipes, master.items, clock, random));
  load.add(
      "POST", "/v1/gacha/{gacha_id}/draws",
      ghost::gacha::draw_handler(master.gachas, master.items, clock, random));
  load.add(
      "POST", "/v1/login-bonus",
      ghost::login_bonus::receive_handler(master.login_bonus_rewards, clock));
  load.add("GET", "/v1/users/me/quests",
           ghost::quest::progress_list_handler(clock));
  load.add("POST", "/v1/quests/{quest_id}/start",
           ghost::quest::start_handler(master.quests, clock));
  load.add(
      "POST", "/v1/quests/{quest_id}/finish",
      ghost::quest::finish_handler(master.quests, master.items, clock, random));
  load.add("GET", "/v1/users/me/wallet", ghost::wallet::balance_handler(clock));
  load.add("GET", "/v1/users/me/stamina", ghost::user::stamina_handler(clock));
  load.add("POST", "/v1/auth/token/refresh",
           ghost::auth::token_refresh_handler(clock));
  load.add("GET", "/v1/limited-items/{limited_item_id}",
           ghost::limited_item::status_handler(clock));
  load.add("POST", "/v1/limited-items/{limited_item_id}/reservations",
           ghost::limited_item::reservation_handler(clock));
  load.add("POST", "/v1/limited-items/{limited_item_id}/purchases",
           ghost::limited_item::purchase_handler(master.items, clock));
  load.add("GET", "/v1/guilds/{guild_id}", ghost::guild::guild_handler(clock));
  load.add("POST", "/v1/guilds/{guild_id}/join",
           ghost::guild::join_handler(clock));
  load.add("POST", "/v1/guilds/{guild_id}/donations",
           ghost::guild::donate_handler(clock));
  load.add("POST", "/v1/friends/requests",
           ghost::friends::friend_request_handler(clock));
  load.add("GET", "/v1/raids/{raid_id}", ghost::raid::status_handler(clock));
  load.add("POST", "/v1/raids/{raid_id}/attacks",
           ghost::raid::attack_handler(clock));
  load.add("POST", "/v1/rankings/{event_id}/scores",
           ghost::ranking::score_handler(master.events, clock));
  load.add("GET", "/v1/rankings/{event_id}",
           ghost::ranking::top_handler(master.events, clock, ranking_cache));
  load.add("GET", "/v1/rankings/{event_id}/me",
           ghost::ranking::my_rank_handler(master.events, clock));
  load.add("POST", "/v1/rooms", ghost::room::create_handler(clock, random));
  load.add("GET", "/v1/rooms/{room_id}", ghost::room::room_handler(clock));
  load.add("POST", "/v1/rooms/{room_id}/join",
           ghost::room::join_handler(clock));
  load.add("POST", "/v1/shop/paid-currency/purchases",
           ghost::shop::paid_currency_handler(master.products, clock));
  load.add("POST", "/v1/shop/receipts/verify",
           ghost::shop::receipt_handler(master.products, clock));
  return load;
}

// 管理用のルート。引数の寿命は load_routes と同じ。
// connections は、今の接続の数を返す。リクエストを受けるたびに呼ばれる。
ghost::server::Server::Router admin_routes(
    const Master& master, ghost::sim::AdjustableClock& clock,
    ghost::sim::Random& random, ghost::sim::Injection& injection,
    ghost::ranking::TopCache& ranking_cache,
    const ghost::metrics::Metrics& metrics,
    std::function<ghost::metrics::ConnectionCounts()> connections) {
  ghost::server::Server::Router admin;
  admin.add("GET", "/metrics",
            ghost::admin::metrics_handler(metrics, std::move(connections)));
  admin.add("PUT", "/admin/clock", ghost::admin::clock_handler(clock));
  admin.add("PUT", "/admin/random", ghost::admin::random_handler(random));
  admin.add("PUT", "/admin/latency", ghost::admin::latency_handler(injection));
  admin.add("PUT", "/admin/faults", ghost::admin::fault_handler(injection));
  admin.add("PUT", "/admin/limited-items/{limited_item_id}",
            ghost::admin::change_limited_item);
  admin.add("PUT", "/admin/raids/{raid_id}", ghost::admin::change_raid(clock));
  admin.add("PUT", "/admin/users/{user_id}",
            ghost::admin::user_handler(master.items, master.quests, clock));
  admin.add("GET", "/admin/tokens", ghost::admin::token_list_handler(clock));
  admin.add("GET", "/admin/state",
            ghost::admin::settings_handler(clock, random, injection));
  admin.add(
      "POST", "/admin/reset",
      ghost::admin::reset_handler(clock, random, injection, ranking_cache));
  return admin;
}

}  // namespace

int main() {
  try {
    const sigset_t signals = block_stop_signals();
    const auto database =
        ghost::db::connection_options_from([](const char* name) {
          // NOLINTNEXTLINE(concurrency-mt-unsafe): スレッドを作る前に読む
          return std::getenv(name);
        });
    // ルートの処理が参照するので、サーバーより先に作り、あとに壊す
    const Master master = load_master(database);
    // このサーバーは、まだリクエストを受け付けていない。残っている処理中の
    // 記録は、前のサーバーが途中で終わったもの
    ghost::idempotency::discard_unfinished(*ghost::db::connect(database));
    const ghost::sim::SystemClock system_clock;
    ghost::sim::AdjustableClock clock(system_clock);
    ghost::metrics::Metrics metrics;
    ghost::sim::Random random;
    ghost::sim::Injection injection(random, ghost::app::endpoint_specs(),
                                    ghost::app::target_specs());
    ghost::ranking::TopCache ranking_cache;
    // 管理用の処理が接続の数を読むので、ルートより先に置き場所を作る。
    // 処理が動くのは run の中だけなので、そのときには必ず入っている
    std::optional<ghost::server::Server> server;

    auto load = load_routes(master, clock, random, ranking_cache);
    auto admin =
        admin_routes(master, clock, random, injection, ranking_cache, metrics,
                     [&server] { return server->load_connections(); });

    // DB の接続をすべて開き終えるまで戻らない。マスターの読み込みからここまでに
    // 届いた止めるシグナルは、開き終えてから効く
    server.emplace(ghost::server::ServerOptions{}, std::move(load),
                   std::move(admin), metrics, injection,
                   [&database] { return ghost::db::connect(database); });
    const int code = run_until_signal(*server, signals);
    if (server->has_running_work()) {
      // 期限までに終わらなかった処理を打ち切る。server を壊すと、
      // ワーカーのスレッドの join で待ち続ける
      std::_Exit(code);
    }
    return code;
  } catch (const std::exception& error) {
    std::cerr << "サーバーを始められない: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
}
