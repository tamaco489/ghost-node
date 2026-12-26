# 公開ヘッダーに libpq の型を出さないので、PRIVATE にする
find_package(PostgreSQL REQUIRED)

ghost_add_library(
  db
  LEVEL
  0
  SOURCES
  src/codec.cpp
  src/connection.cpp
  src/environment.cpp
  src/error.cpp
  src/loaded_table.cpp
  src/value.cpp)
target_link_libraries(ghost_db PRIVATE PostgreSQL::PostgreSQL)

ghost_add_unit_test(
  db
  SOURCES
  src/codec.test.cpp
  src/connection.test.cpp
  src/environment.test.cpp
  src/loaded_table.test.cpp
  src/value.test.cpp)

ghost_add_integration_test(db SOURCES src/connection.integration.test.cpp)
