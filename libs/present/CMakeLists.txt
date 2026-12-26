ghost_add_library(present LEVEL 5 SOURCES src/present_list.cpp src/presents.cpp
                                          src/receive_all.cpp src/reward.cpp)
target_link_libraries(
  ghost_present
  PUBLIC ghost::db
         ghost::master
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::http
          ghost::inventory
          ghost::wallet)

ghost_add_unit_test(present SOURCES src/reward.test.cpp)

ghost_add_integration_test(
  present
  SOURCES
  src/presents.integration.test.cpp
  LIBS
  ghost::auth
  ghost::http
  ghost::inventory
  ghost::test_support
  ghost::wallet)
