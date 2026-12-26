ghost_add_library(master LEVEL 3 SOURCES src/events.cpp src/gachas.cpp
                  src/items.cpp src/login_bonus_rewards.cpp src/quests.cpp
                  src/recipes.cpp src/version.cpp)
target_link_libraries(
  ghost_master
  PUBLIC ghost::db
         ghost::http
         ghost::server
         ghost::sim)

ghost_add_unit_test(
  master
  SOURCES
  src/events.test.cpp
  src/gachas.test.cpp
  src/items.test.cpp
  src/items_list.test.cpp
  src/login_bonus_rewards.test.cpp
  src/quests.test.cpp
  src/recipes.test.cpp
  src/version.test.cpp
  LIBS
  ghost::metrics)

ghost_add_integration_test(
  master SOURCES src/items.integration.test.cpp src/master.integration.test.cpp
  LIBS ghost::test_support)
