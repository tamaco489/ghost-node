ghost_add_library(notice LEVEL 6 SOURCES src/notices.cpp)
target_link_libraries(
  ghost_notice
  PUBLIC ghost::db
         ghost::server
         ghost::sim
  PRIVATE ghost::http)

ghost_add_unit_test(notice SOURCES src/notices.test.cpp LIBS ghost::http)

ghost_add_integration_test(notice SOURCES src/notices.integration.test.cpp LIBS
                           ghost::test_support)
