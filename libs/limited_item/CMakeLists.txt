ghost_add_library(
  limited_item
  LEVEL
  6
  SOURCES
  src/purchase.cpp
  src/reservation.cpp
  src/status.cpp
  src/stock.cpp
  src/user_status.cpp)
target_link_libraries(
  ghost_limited_item
  PUBLIC ghost::db
         ghost::http
         ghost::inventory
         ghost::master
         ghost::server
         ghost::sim
         ghost::wallet
  PRIVATE ghost::auth
          ghost::history
          ghost::idempotency)

ghost_add_unit_test(
  limited_item SOURCES src/purchase.test.cpp src/reservation.test.cpp
                       src/status.test.cpp src/stock.test.cpp)

ghost_add_integration_test(
  limited_item
  SOURCES
  src/purchase.integration.test.cpp
  src/reservation.integration.test.cpp
  src/status.integration.test.cpp
  src/stock.integration.test.cpp
  src/user_status.integration.test.cpp
  LIBS
  ghost::test_support)
