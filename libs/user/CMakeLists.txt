ghost_add_library(
  user
  LEVEL
  4
  SOURCES
  src/profile.cpp
  src/stamina.cpp
  src/stamina_handler.cpp
  src/stamina_store.cpp)
target_link_libraries(
  ghost_user
  PUBLIC ghost::db
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::http)

ghost_add_unit_test(
  user
  SOURCES
  src/profile.test.cpp
  src/stamina.test.cpp
  LIBS
  ghost::db
  ghost::http
  ghost::metrics)

ghost_add_integration_test(
  user
  SOURCES
  src/profile.integration.test.cpp
  src/stamina.integration.test.cpp
  LIBS
  ghost::db
  ghost::http
  ghost::test_support)
