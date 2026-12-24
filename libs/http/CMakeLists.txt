ghost_add_library(http LEVEL 0 SOURCES src/request_parser.cpp
                                       src/response_writer.cpp src/syntax.cpp)

ghost_add_unit_test(http SOURCES src/request_parser.test.cpp
                    src/response_writer.test.cpp)
