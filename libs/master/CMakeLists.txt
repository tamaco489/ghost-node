ghost_add_library(master LEVEL 3 SOURCES src/items.cpp)
target_link_libraries(ghost_master PUBLIC ghost::db ghost::http ghost::server)

ghost_add_unit_test(
  master
  SOURCES
  src/items.test.cpp
  LIBS
  ghost::metrics
  ghost::sim)

ghost_add_integration_test(master SOURCES src/items.integration.test.cpp)
