ghost_add_library(auth LEVEL 3 SOURCES src/auth.cpp src/token.cpp)
target_link_libraries(ghost_auth PUBLIC ghost::db ghost::http ghost::server
                                        ghost::sim)

ghost_add_unit_test(auth SOURCES src/auth.test.cpp src/authenticated_worker.test.cpp
                                 src/token.test.cpp)

ghost_add_integration_test(auth SOURCES src/auth.integration.test.cpp)
