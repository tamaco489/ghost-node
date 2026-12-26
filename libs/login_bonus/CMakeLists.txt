ghost_add_library(login_bonus LEVEL 6 SOURCES src/receive.cpp src/state.cpp)
target_link_libraries(
  ghost_login_bonus
  PUBLIC ghost::db
         ghost::master
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::http
          ghost::present)

ghost_add_unit_test(login_bonus SOURCES src/state.test.cpp)

ghost_add_integration_test(
  login_bonus
  SOURCES
  src/receive.integration.test.cpp
  LIBS
  ghost::auth
  ghost::http
  ghost::present
  ghost::test_support)
