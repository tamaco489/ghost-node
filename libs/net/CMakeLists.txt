ghost_add_library(
  net
  LEVEL
  0
  SOURCES
  src/epoll_poller.cpp
  src/event_loop.cpp
  src/listener.cpp
  src/socket.cpp
  src/tcp_server.cpp)

ghost_add_unit_test(net SOURCES src/event_loop.test.cpp src/tcp_server.test.cpp)
