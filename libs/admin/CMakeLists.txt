ghost_add_library(
  admin
  LEVEL
  7
  SOURCES
  src/clock_handler.cpp
  src/date_time.cpp
  src/fault_handler.cpp
  src/latency_handler.cpp
  src/limited_item_handler.cpp
  src/metrics_handler.cpp
  src/raid_handler.cpp
  src/random_handler.cpp
  src/reset_handler.cpp
  src/settings_handler.cpp
  src/settings_json.cpp
  src/token_list_handler.cpp
  src/user_handler.cpp
  src/user_inventory_change.cpp
  src/user_limited_item_change.cpp
  src/user_login_bonus_change.cpp
  src/user_present_change.cpp
  src/user_quest_change.cpp)
target_link_libraries(
  ghost_admin
  PUBLIC ghost::master
         ghost::metrics
         ghost::ranking
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::db
          ghost::friend
          ghost::guild
          ghost::http
          ghost::idempotency
          ghost::inventory
          ghost::limited_item
          ghost::login_bonus
          ghost::present
          ghost::quest
          ghost::raid
          ghost::room
          ghost::shop
          ghost::user
          ghost::wallet)

ghost_add_unit_test(
  admin
  SOURCES
  src/clock_handler.test.cpp
  src/fault_handler.test.cpp
  src/latency_handler.test.cpp
  src/limited_item_handler.test.cpp
  src/metrics_handler.test.cpp
  src/raid_handler.test.cpp
  src/random_handler.test.cpp
  src/reset_handler.test.cpp
  src/reset_handler_targets.test.cpp
  src/settings_handler.test.cpp
  src/token_list_handler.test.cpp
  src/user_handler.test.cpp
  LIBS
  ghost::db)

ghost_add_integration_test(admin SOURCES src/state_handlers.integration.test.cpp
                           LIBS ghost::db ghost::test_support)
