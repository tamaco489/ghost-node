ghost_add_library(sim LEVEL 0 SOURCES src/adjustable_clock.cpp src/clock.cpp
                                      src/injection.cpp src/random.cpp
                                      src/rfc3339.cpp)

ghost_add_unit_test(
  sim SOURCES src/adjustable_clock.test.cpp src/clock.test.cpp
              src/injection.test.cpp src/random.test.cpp
              src/rfc3339.test.cpp
              src/truncate.test.cpp)
