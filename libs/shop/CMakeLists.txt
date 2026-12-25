ghost_add_library(shop LEVEL 6 SOURCES src/products.cpp src/receipt.cpp
                                       src/receipt_handler.cpp)
target_link_libraries(
  ghost_shop
  PUBLIC ghost::db ghost::http ghost::server ghost::sim ghost::wallet
  PRIVATE ghost::auth ghost::master)

ghost_add_unit_test(shop SOURCES src/receipt.test.cpp)

ghost_add_integration_test(shop SOURCES src/receipt.integration.test.cpp)
