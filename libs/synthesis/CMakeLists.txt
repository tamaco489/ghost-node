ghost_add_library(synthesis LEVEL 6 SOURCES src/rules.cpp src/synthesize.cpp)
target_link_libraries(
  ghost_synthesis
  PUBLIC ghost::master
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::db
          ghost::history
          ghost::http
          ghost::inventory
          ghost::wallet)

ghost_add_unit_test(synthesis SOURCES src/rules.test.cpp LIBS ghost::http)

ghost_add_integration_test(
  synthesis
  SOURCES
  src/synthesize.integration.test.cpp
  LIBS
  ghost::auth
  ghost::db
  ghost::http
  ghost::inventory
  ghost::test_support
  ghost::wallet)
