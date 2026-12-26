ghost_add_library(item_use LEVEL 5 SOURCES src/use_item.cpp)
target_link_libraries(
  ghost_item_use
  PUBLIC ghost::db
         ghost::http
         ghost::master
         ghost::server
         ghost::sim
         ghost::user
  PRIVATE ghost::auth
          ghost::inventory)

ghost_add_integration_test(
  item_use SOURCES src/use_item.integration.test.cpp LIBS ghost::test_support)
