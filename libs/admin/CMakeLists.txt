ghost_add_library(
  admin
  LEVEL
  7
  SOURCES
  src/clock_handler.cpp
  src/latency_handler.cpp
  src/metrics_handler.cpp
  src/random_handler.cpp)
target_link_libraries(
  ghost_admin
  PUBLIC ghost::metrics ghost::server ghost::sim
  PRIVATE ghost::http)

ghost_add_unit_test(
  admin
  SOURCES
  src/clock_handler.test.cpp
  src/latency_handler.test.cpp
  src/metrics_handler.test.cpp
  src/random_handler.test.cpp)
