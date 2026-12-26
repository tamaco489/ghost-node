ghost_add_library(
  shop
  LEVEL
  6
  SOURCES
  src/paid_currency.cpp
  src/paid_currency_handler.cpp
  src/products.cpp
  src/receipt.cpp
  src/receipt_handler.cpp)
target_link_libraries(
  ghost_shop
  PUBLIC ghost::db
         ghost::http
         ghost::server
         ghost::sim
         ghost::wallet
  PRIVATE ghost::auth
          ghost::history
          ghost::idempotency)

ghost_add_unit_test(shop SOURCES src/paid_currency.test.cpp
                                 src/receipt.test.cpp)

ghost_add_integration_test(shop SOURCES src/paid_currency.integration.test.cpp
                                        src/receipt.integration.test.cpp
                           LIBS ghost::test_support)
