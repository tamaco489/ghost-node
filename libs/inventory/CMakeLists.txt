ghost_add_library(inventory LEVEL 4 SOURCES src/discard.cpp
                                            src/inventory_list.cpp
                                            src/slots.cpp)
target_link_libraries(
  ghost_inventory
  PUBLIC ghost::db
         ghost::http
         ghost::master
         ghost::server
         ghost::sim
  PRIVATE ghost::auth)

ghost_add_unit_test(inventory SOURCES src/inventory_list.test.cpp)

ghost_add_integration_test(
  inventory SOURCES src/inventory_list.integration.test.cpp
                    src/slots.integration.test.cpp LIBS ghost::auth
                    ghost::test_support)
