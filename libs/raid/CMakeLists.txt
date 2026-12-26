ghost_add_library(raid LEVEL 6 SOURCES src/attack.cpp src/state.cpp)
target_link_libraries(
  ghost_raid
  PUBLIC ghost::db
         ghost::http
         ghost::server
         ghost::sim
  PRIVATE ghost::auth)

ghost_add_unit_test(raid SOURCES src/attack.test.cpp src/state.test.cpp)

ghost_add_integration_test(raid SOURCES src/raid.integration.test.cpp LIBS
                           ghost::test_support)
