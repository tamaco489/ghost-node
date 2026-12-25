ghost_add_library(
  http
  LEVEL
  0
  SOURCES
  src/error.cpp
  src/if_none_match.cpp
  src/json_body.cpp
  src/json_response.cpp
  src/percent_encoding.cpp
  src/query.cpp
  src/request_parser.cpp
  src/response_writer.cpp
  src/syntax.cpp)
target_link_libraries(ghost_http PUBLIC nlohmann_json::nlohmann_json)

ghost_add_unit_test(
  http
  SOURCES
  src/error.test.cpp
  src/if_none_match.test.cpp
  src/json_body.test.cpp
  src/json_response.test.cpp
  src/percent_encoding.test.cpp
  src/query.test.cpp
  src/request_parser.test.cpp
  src/response_writer.test.cpp)
