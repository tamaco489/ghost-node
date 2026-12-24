ghost_add_library(admin LEVEL 7 SOURCES src/metrics_handler.cpp)
target_link_libraries(
  ghost_admin
  PUBLIC ghost::metrics ghost::server
  PRIVATE ghost::http)

ghost_add_unit_test(admin SOURCES src/metrics_handler.test.cpp)
