ghost_add_library(gacha LEVEL 6 SOURCES src/draw.cpp src/rules.cpp)
target_link_libraries(
  ghost_gacha
  PUBLIC ghost::db
         ghost::http
         ghost::inventory
         ghost::master
         ghost::server
         ghost::sim
         ghost::wallet
  PRIVATE ghost::auth
          ghost::history
          ghost::idempotency)

ghost_add_unit_test(gacha SOURCES src/rules.test.cpp)

ghost_add_integration_test(gacha SOURCES src/draw.integration.test.cpp)
