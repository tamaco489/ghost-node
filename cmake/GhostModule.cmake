# libs/<モジュール>/ のターゲットを作る関数と、作り方の誤りを見つける検査。
# 検査は configure で動く。

# ghost_add_library と ghost_add_executable の引数を読む。
# 結果は arg_LEVEL と arg_SOURCES に入る。
# 関数にすると PARSE_ARGV が呼び出し元の引数を読めないので、マクロにする
macro(ghost_parse_module_arguments)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "LEVEL" "SOURCES")
  if(arg_UNPARSED_ARGUMENTS
     OR NOT arg_LEVEL MATCHES "^[0-9]+$"
     OR NOT arg_SOURCES)
    message(FATAL_ERROR "使い方: ${CMAKE_CURRENT_FUNCTION}(<モジュール> LEVEL <段> "
                        "SOURCES <ソース>...)。段は 0 以上の整数")
  endif()
endmacro()

# ghost_<モジュール> と、別名 ghost::<モジュール> を作る。
# include/ は、リンクしたターゲットにも見える。
# src/ は、このモジュールの中だけで見える。
# 使い方: ghost_add_library(<モジュール> LEVEL <段> SOURCES <ソース>...)
# 段は 0 以上の整数。依存してよいのは、段が自分より小さいモジュールだけ。
# ソースは 1 つ以上要る。ヘッダーだけのモジュールは作れない。
# ほかのモジュールを使うときは、続けて target_link_libraries を書く。
# 公開ヘッダーで使うものは PUBLIC、src/ の中だけで使うものは PRIVATE にする。
function(ghost_add_library module)
  ghost_parse_module_arguments()
  add_library(ghost_${module} STATIC ${arg_SOURCES})
  add_library(ghost::${module} ALIAS ghost_${module})
  set_property(TARGET ghost_${module} PROPERTY GHOST_LEVEL ${arg_LEVEL})
  target_include_directories(
    ghost_${module}
    PUBLIC include
    PRIVATE src)
  target_link_libraries(ghost_${module} PRIVATE ghost::build_options)
endfunction()

# 実行ファイルのモジュールを作る。段の決まりは ghost_add_library と同じ。
# 使い方: ghost_add_executable(<モジュール> LEVEL <段> SOURCES <ソース>...)
function(ghost_add_executable module)
  ghost_parse_module_arguments()
  add_executable(ghost_${module} ${arg_SOURCES})
  add_executable(ghost::${module} ALIAS ghost_${module})
  set_property(TARGET ghost_${module} PROPERTY GHOST_LEVEL ${arg_LEVEL})
  target_include_directories(ghost_${module} PRIVATE src)
  target_link_libraries(ghost_${module} PRIVATE ghost::build_options)
endfunction()

# target の直接の依存に、段が自分より小さくないモジュールがあれば失敗にする。
# 直接の依存がすべて下の段なら循環は起きないので、間接の依存は見ない。
function(ghost_check_level target)
  get_property(level TARGET ${target} PROPERTY GHOST_LEVEL)
  if("${level}" STREQUAL "")
    # 単体テストの実行ファイルは段を持たない。
    # ほかから依存されず、循環の原因にならない。
    # ライブラリに段がないと、それを挟んだ循環を見逃す
    get_property(type TARGET ${target} PROPERTY TYPE)
    if(NOT type MATCHES "^(EXECUTABLE|UTILITY)$")
      message(SEND_ERROR "${target} に段がない。cmake/GhostModule.cmake の関数で作る")
    endif()
    return()
  endif()

  # PRIVATE は LINK_LIBRARIES に、INTERFACE は INTERFACE_LINK_LIBRARIES に入る。
  # PUBLIC は両方に入る。
  # 要素の比較ではなく、正規表現で探す。
  # $<LINK_ONLY:ghost::foo> などの式の中の名前も拾うため
  # DOC: https://cmake.org/cmake/help/v3.31/command/target_link_libraries.html
  get_property(libraries TARGET ${target} PROPERTY LINK_LIBRARIES)
  get_property(interface_libraries TARGET ${target} PROPERTY INTERFACE_LINK_LIBRARIES)
  string(REGEX MATCHALL "ghost(::|_)[A-Za-z0-9_.+-]+" dependencies
               "${libraries};${interface_libraries}")
  list(TRANSFORM dependencies REPLACE "^ghost::" "ghost_")
  list(REMOVE_DUPLICATES dependencies)
  list(REMOVE_ITEM dependencies ghost_build_options)

  foreach(dependency IN LISTS dependencies)
    if(NOT TARGET ${dependency})
      continue()
    endif()
    get_property(dependency_level TARGET ${dependency} PROPERTY GHOST_LEVEL)
    if("${dependency_level}" STREQUAL "")
      message(SEND_ERROR "${target} (段 ${level}) が、段のない ${dependency} に依存している。"
                         "cmake/GhostModule.cmake の関数で作る")
      continue()
    endif()
    if(NOT dependency_level LESS level)
      message(SEND_ERROR "${target} (段 ${level}) が ${dependency} (段 ${dependency_level}) "
                         "に依存している。依存してよいのは、段が自分より小さいモジュールだけ")
    endif()
  endforeach()
endfunction()

# libs/ と tests/ のターゲットに、次のものがあれば失敗にする。
# - ghost::build_options をリンクしていないターゲット。
#   警告もサニタイザーも効かない
# - 段が自分より小さくないモジュールへの依存 (循環、段の逆向き、同じ段どうし)
# - 段のないライブラリ
function(ghost_check_targets)
  # build/ の下の GoogleTest は対象にしない
  set(directories "")
  get_property(children DIRECTORY "${PROJECT_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
  foreach(child IN LISTS children)
    cmake_path(RELATIVE_PATH child BASE_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE relative)
    if(relative MATCHES "^(libs|tests)(/|$)")
      list(APPEND directories "${child}")
    endif()
  endforeach()

  while(directories)
    list(POP_FRONT directories directory)
    get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    list(APPEND directories ${children})
    get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS targets)
      get_property(type TARGET ${target} PROPERTY TYPE)
      get_property(libraries TARGET ${target} PROPERTY LINK_LIBRARIES)
      if(NOT type MATCHES "^(INTERFACE_LIBRARY|UTILITY)$"
         AND NOT "ghost::build_options" IN_LIST libraries)
        message(SEND_ERROR "${target} が ghost::build_options をリンクしていない。"
                           "cmake/GhostModule.cmake の関数で作る")
      endif()
      ghost_check_level(${target})
    endforeach()
  endwhile()
endfunction()

# テストを登録する関数に渡していない *.test.cpp があれば失敗にする。
# 渡さないと実行されない。
function(ghost_check_test_sources)
  # CONFIGURE_DEPENDS: ファイルを足したあとのビルドでも、検査をやり直す
  set(test_patterns "${PROJECT_SOURCE_DIR}/libs/*.test.cpp")
  if(BUILD_TESTING)
    # OFF のときは、tests/ を読み込まない
    list(APPEND test_patterns "${PROJECT_SOURCE_DIR}/tests/*.test.cpp")
  endif()
  file(GLOB_RECURSE test_sources CONFIGURE_DEPENDS ${test_patterns})
  if(NOT BUILD_TESTING)
    # libs/CMakeLists.txt が test_support を読み込まないので、登録されない
    list(FILTER test_sources EXCLUDE REGEX "/libs/test_support/")
  endif()
  get_property(registered GLOBAL PROPERTY GHOST_TEST_SOURCES)
  list(REMOVE_ITEM test_sources ${registered})
  foreach(source IN LISTS test_sources)
    message(SEND_ERROR "${source} が登録されていない。cmake/GhostUnitTest.cmake の"
                       "ghost_add_unit_test などに渡す")
  endforeach()
endfunction()

# 製品のコードから、テスト用のヘッダーを読んでいれば失敗にする。
# テスト用のヘッダーは、src/ の test_ で始まるパスのもの。
# CI は、それだけの変更では、依存するモジュールのテストを動かさない。
function(ghost_check_test_headers)
  file(GLOB_RECURSE product_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/libs/*.cpp"
       "${PROJECT_SOURCE_DIR}/libs/*.hpp")
  list(FILTER product_sources EXCLUDE REGEX "(\\.test\\.cpp|/src/test_.*\\.hpp)$")
  # src/ からのパスと、src/ を経由する相対パスを見る。
  # 公開ヘッダー (ghost/<モジュール>/test_*.hpp) は止めない
  set(test_header_pattern
      "^[ \t]*#[ \t]*include[ \t]*[<\"](([^>\"]*/)?src/|(\\.\\.?/)*)test_[^>\"]*\\.hpp[>\"]")
  foreach(source IN LISTS product_sources)
    file(STRINGS "${source}" test_headers REGEX "${test_header_pattern}")
    if(test_headers)
      message(SEND_ERROR "${source} が、テスト用のヘッダーを読んでいる: ${test_headers}")
    endif()
  endforeach()
endfunction()

# 上の検査をすべて行い、誤りを configure の失敗にする。
# すべての add_subdirectory のあとに呼ぶ。
function(ghost_check_modules)
  ghost_check_targets()
  ghost_check_test_sources()
  ghost_check_test_headers()
endfunction()
