ghost_add_library(server LEVEL 2 SOURCES src/endpoint_injection.cpp src/handler.cpp
                                         src/http_server.cpp src/respond.cpp
                                         src/server.cpp src/worker_pool.cpp)
target_link_libraries(
  ghost_server
  PUBLIC ghost::db
         ghost::http
         ghost::metrics
         ghost::net
         ghost::router
         ghost::sim)

ghost_add_unit_test(
  server
  SOURCES
  src/endpoint_injection.test.cpp
  src/handler.test.cpp
  src/respond.test.cpp
  src/server.test.cpp
  src/server_injection.test.cpp
  src/server_metrics.test.cpp
  src/server_stop.test.cpp
  src/server_suspend.test.cpp
  src/worker_pool.test.cpp)

ghost_add_integration_test(server SOURCES src/server.integration.test.cpp LIBS
                           ghost::test_support)
