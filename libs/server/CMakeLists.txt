ghost_add_library(server LEVEL 2 SOURCES src/http_server.cpp src/server.cpp
                                         src/worker_pool.cpp)
target_link_libraries(
  ghost_server
  PUBLIC ghost::db ghost::http ghost::metrics ghost::net ghost::router
  PRIVATE ghost::sim)

ghost_add_unit_test(
  server
  SOURCES
  src/handler.test.cpp
  src/server.test.cpp
  src/worker_pool.test.cpp)

ghost_add_integration_test(server SOURCES src/server.integration.test.cpp)
