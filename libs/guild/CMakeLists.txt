ghost_add_library(guild LEVEL 6 SOURCES src/guild.cpp)
target_link_libraries(
  ghost_guild
  PUBLIC ghost::db
         ghost::http
         ghost::server
         ghost::sim
  PRIVATE ghost::auth)

ghost_add_unit_test(guild SOURCES src/guild.test.cpp)

ghost_add_integration_test(guild SOURCES src/guild.integration.test.cpp LIBS
                           ghost::test_support)
