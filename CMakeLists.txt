cmake_minimum_required(VERSION 3.31)

project(ghost-node LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# modules は使わない。C++20 では既定で走査が動き、そのための道具が必要になる
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# clang-tidy が読む compile_commands.json を出力する
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

option(BUILD_TESTING "テストを作る。OFF なら GoogleTest も取得しない" ON)
if(BUILD_TESTING)
  enable_testing()
endif()

include(GhostBuildOptions)
include(GhostJson)
include(GhostModule)
include(GhostUnitTest)

add_subdirectory(libs/admin)
add_subdirectory(libs/auth)
add_subdirectory(libs/db)
add_subdirectory(libs/http)
add_subdirectory(libs/idempotency)
add_subdirectory(libs/limited_item)
add_subdirectory(libs/master)
add_subdirectory(libs/metrics)
add_subdirectory(libs/net)
add_subdirectory(libs/notice)
add_subdirectory(libs/router)
add_subdirectory(libs/server)
add_subdirectory(libs/sim)
add_subdirectory(libs/user)
add_subdirectory(libs/app)
if(BUILD_TESTING)
  add_subdirectory(tests/scenario)
endif()

ghost_check_modules()
