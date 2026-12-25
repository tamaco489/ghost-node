ghost_add_library(inventory LEVEL 4 SOURCES src/inventory_list.cpp)
target_link_libraries(
  ghost_inventory
  PUBLIC ghost::master ghost::server ghost::sim
  PRIVATE ghost::auth ghost::db ghost::http)

ghost_add_unit_test(inventory SOURCES src/inventory_list.test.cpp LIBS ghost::db
                    ghost::http)

ghost_add_integration_test(
  inventory
  SOURCES
  src/inventory_list.integration.test.cpp
  LIBS
  ghost::db
  ghost::http)
