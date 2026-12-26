ghost_add_library(friend LEVEL 6 SOURCES src/friend_request.cpp)
target_link_libraries(
  ghost_friend
  PUBLIC ghost::db
         ghost::http
         ghost::server
         ghost::sim
  PRIVATE ghost::auth)

ghost_add_unit_test(friend SOURCES src/friend_request.test.cpp)

ghost_add_integration_test(
  friend SOURCES src/friend_request.integration.test.cpp LIBS
                 ghost::test_support)
