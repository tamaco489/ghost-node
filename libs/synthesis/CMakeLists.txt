ghost_add_library(synthesis LEVEL 6 SOURCES src/rules.cpp src/synthesize.cpp)
target_link_libraries(
  ghost_synthesis
  PUBLIC ghost::db
         ghost::http
         ghost::inventory
         ghost::master
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::history
          ghost::wallet)

ghost_add_unit_test(synthesis SOURCES src/rules.test.cpp)

ghost_add_integration_test(
  synthesis
  SOURCES
  src/synthesize.integration.test.cpp
  LIBS
  ghost::auth
  ghost::wallet)
