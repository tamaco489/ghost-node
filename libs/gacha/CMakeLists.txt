ghost_add_library(gacha LEVEL 6 SOURCES src/draw.cpp src/rules.cpp)
target_link_libraries(
  ghost_gacha
  PUBLIC ghost::master
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::db
          ghost::history
          ghost::http
          ghost::idempotency
          ghost::inventory
          ghost::wallet)

ghost_add_unit_test(gacha SOURCES src/rules.test.cpp LIBS ghost::wallet)

ghost_add_integration_test(
  gacha
  SOURCES
  src/draw.integration.test.cpp
  LIBS
  ghost::db
  ghost::http
  ghost::test_support)
