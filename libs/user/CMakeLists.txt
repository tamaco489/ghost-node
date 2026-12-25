ghost_add_library(user LEVEL 4 SOURCES src/profile.cpp)
target_link_libraries(
  ghost_user
  PUBLIC ghost::server ghost::sim
  PRIVATE ghost::auth ghost::db ghost::http)

ghost_add_unit_test(
  user
  SOURCES
  src/profile.test.cpp
  LIBS
  ghost::db
  ghost::http
  ghost::metrics)

ghost_add_integration_test(
  user
  SOURCES
  src/profile.integration.test.cpp
  LIBS
  ghost::db
  ghost::http)
