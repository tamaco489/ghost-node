ghost_add_library(router LEVEL 1 SOURCES src/route_table.cpp)
target_link_libraries(ghost_router PUBLIC ghost::http)

ghost_add_unit_test(router SOURCES src/router.test.cpp)
