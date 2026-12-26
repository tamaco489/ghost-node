# 警告とサニタイザーの設定。
# GhostModule.cmake と GhostUnitTest.cmake の関数がリンクする。

set(GHOST_SANITIZERS
    ""
    CACHE STRING "-fsanitize= に渡す値 (address,undefined / thread / 空)")

set(ghost_sanitizer_flags "")
if(GHOST_SANITIZERS)
  # _FORTIFY_SOURCE は、サニタイザーの検出を妨げるので付けない
  set(ghost_sanitizer_flags
      "-fsanitize=${GHOST_SANITIZERS}"
      -fno-sanitize-recover=all -fno-omit-frame-pointer -O1)
endif()

add_library(ghost_build_options INTERFACE)
add_library(ghost::build_options ALIAS ghost_build_options)

target_compile_options(
  ghost_build_options
  INTERFACE -Wall
            -Wextra
            -Wshadow
            -Wconversion
            -Wsign-conversion
            -Wnon-virtual-dtor
            -Werror
            ${ghost_sanitizer_flags})
target_link_options(ghost_build_options INTERFACE ${ghost_sanitizer_flags})
