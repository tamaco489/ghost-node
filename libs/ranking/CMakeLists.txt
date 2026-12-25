ghost_add_library(ranking LEVEL 6 SOURCES src/scores.cpp)
target_link_libraries(
  ghost_ranking
  PUBLIC ghost::db ghost::http ghost::master ghost::server ghost::sim
  PRIVATE ghost::auth)

ghost_add_unit_test(ranking SOURCES src/scores.test.cpp)

ghost_add_integration_test(ranking SOURCES src/scores.integration.test.cpp)
