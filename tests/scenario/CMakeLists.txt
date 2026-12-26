# テストのクライアントは、ghost:: のモジュールを使わない。
# HTTP の解析などをサーバーと共有すると、同じ誤り方をして、誤りを見逃す
find_package(CURL REQUIRED)
# 応答だけでなく、DB の値も確かめる
find_package(PostgreSQL REQUIRED)

ghost_add_scenario_test(
  SOURCES
  main.cpp
  support/concurrent_requests.cpp
  support/database.cpp
  support/error_response.cpp
  support/http_client.cpp
  support/metrics.cpp
  support/request.cpp
  support/scenario_test.cpp
  admin_settings.test.cpp
  admin_state.test.cpp
  admin_tokens.test.cpp
  error_response.test.cpp
  events.test.cpp
  faults.test.cpp
  friend_request.test.cpp
  gacha.test.cpp
  guild_donations.test.cpp
  guilds.test.cpp
  health.test.cpp
  histories.test.cpp
  inventory.test.cpp
  item_use.test.cpp
  limited_item.test.cpp
  login_bonus.test.cpp
  master_item.test.cpp
  master_lists.test.cpp
  metrics.test.cpp
  notices.test.cpp
  paid_currency.test.cpp
  presents.test.cpp
  purchase.test.cpp
  quests.test.cpp
  raid.test.cpp
  ranking.test.cpp
  receipts.test.cpp
  reservation.test.cpp
  rooms.test.cpp
  synthesis.test.cpp
  token_refresh.test.cpp
  users_me.test.cpp
  wallet_stamina.test.cpp
  LIBS
  CURL::libcurl
  PostgreSQL::PostgreSQL
  nlohmann_json::nlohmann_json)
