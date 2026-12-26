ghost_add_library(
  idempotency
  LEVEL
  4
  SOURCES
  src/idempotency.cpp
  src/request_identity.cpp
  src/run_registered_on_worker.cpp)
target_link_libraries(
  ghost_idempotency
  PUBLIC ghost::db
         ghost::http
         ghost::server
         ghost::sim)

ghost_add_unit_test(
  idempotency
  SOURCES
  src/idempotency.test.cpp
  src/request_identity.test.cpp
  src/run_registered_on_worker.test.cpp)

ghost_add_integration_test(
  idempotency SOURCES src/idempotency.integration.test.cpp LIBS ghost::auth
                                                           ghost::test_support)
