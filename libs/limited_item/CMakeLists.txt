ghost_add_library(limited_item LEVEL 6 SOURCES src/stock.cpp)
target_link_libraries(ghost_limited_item PUBLIC ghost::db ghost::http
                                                ghost::sim)

ghost_add_unit_test(limited_item SOURCES src/stock.test.cpp)

ghost_add_integration_test(limited_item SOURCES src/stock.integration.test.cpp)
