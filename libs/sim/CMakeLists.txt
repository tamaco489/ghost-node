ghost_add_library(sim src/adjustable_clock.cpp src/clock.cpp src/random.cpp)

ghost_add_unit_test(sim SOURCES src/adjustable_clock.test.cpp src/clock.test.cpp
                                src/random.test.cpp)
