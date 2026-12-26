ghost_add_library(
  quest
  LEVEL
  5
  SOURCES
  src/draw.cpp
  src/finish.cpp
  src/progress.cpp
  src/progress_list.cpp
  src/request.cpp
  src/start.cpp)
target_link_libraries(
  ghost_quest
  PUBLIC ghost::db
         ghost::http
         ghost::master
         ghost::server
         ghost::sim
         ghost::user
  PRIVATE ghost::auth
          ghost::inventory)

ghost_add_unit_test(quest SOURCES src/draw.test.cpp)

ghost_add_integration_test(quest SOURCES src/quests.integration.test.cpp LIBS
                           ghost::auth ghost::test_support)
