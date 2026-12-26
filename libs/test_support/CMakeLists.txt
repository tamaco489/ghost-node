# テストだけが使う、モジュールの間で共有する補助。
# 段を app より上にし、製品のコードがリンクしたら configure を失敗させる。
ghost_add_library(
  test_support
  LEVEL
  9
  SOURCES
  src/database.cpp
  src/run_concurrently.cpp
  src/steps.cpp)
target_link_libraries(
  ghost_test_support PUBLIC ghost::db ghost::http ghost::server ghost::sim
                            GTest::gtest)
