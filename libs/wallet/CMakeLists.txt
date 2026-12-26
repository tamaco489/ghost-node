ghost_add_library(wallet LEVEL 4 SOURCES src/balance.cpp src/balance_handler.cpp)
target_link_libraries(
  ghost_wallet
  PUBLIC ghost::db
         ghost::server
         ghost::sim
  PRIVATE ghost::auth
          ghost::http)

ghost_add_integration_test(wallet SOURCES src/balance.integration.test.cpp LIBS
                           ghost::http ghost::test_support)
