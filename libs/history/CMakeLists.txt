ghost_add_library(history LEVEL 4 SOURCES src/history_entry.cpp
                                          src/history_list.cpp)
target_link_libraries(
  ghost_history
  PUBLIC ghost::db
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::http)

ghost_add_unit_test(history SOURCES src/history_list.test.cpp LIBS ghost::db
                    ghost::http)

ghost_add_integration_test(
  history
  SOURCES
  src/history_list.integration.test.cpp
  LIBS
  ghost::db
  ghost::http
  ghost::test_support)
