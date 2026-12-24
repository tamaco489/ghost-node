# libs/<モジュール>/ のターゲットを作る関数と、作り方の誤りを configure で見つける検査。

# ghost_<モジュール> と、別名 ghost::<モジュール> を作る。
# include/ は、リンクしたターゲットにも見える。src/ は、このモジュールの中だけで見える。
# 使い方: ghost_add_library(<モジュール> <ソース>...)
# ソースは 1 つ以上要る。ヘッダーだけのモジュールは作れない。
# ほかのモジュールを使うときは、続けて target_link_libraries を書く。
# 公開ヘッダーで使うものは PUBLIC、src/ の中だけで使うものは PRIVATE にする。
function(ghost_add_library module)
  add_library(ghost_${module} STATIC ${ARGN})
  add_library(ghost::${module} ALIAS ghost_${module})
  target_include_directories(
    ghost_${module}
    PUBLIC include
    PRIVATE src)
  target_link_libraries(ghost_${module} PRIVATE ghost::build_options)
endfunction()

# 実行ファイルのモジュールを作る。
# 使い方: ghost_add_executable(<モジュール> <ソース>...)
function(ghost_add_executable module)
  add_executable(ghost_${module} ${ARGN})
  add_executable(ghost::${module} ALIAS ghost_${module})
  target_include_directories(ghost_${module} PRIVATE src)
  target_link_libraries(ghost_${module} PRIVATE ghost::build_options)
endfunction()

# libs/ と tests/ の次の誤りを、configure の失敗にする。すべての add_subdirectory のあとに呼ぶ。
# - ghost::build_options をリンクしていないターゲット (警告もサニタイザーも効かない)
# - ghost_add_unit_test に渡していない libs/ の *.test.cpp (実行されない)
function(ghost_check_modules)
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
      get_target_property(type ${target} TYPE)
      get_target_property(libraries ${target} LINK_LIBRARIES)
      if(NOT type MATCHES "^(INTERFACE_LIBRARY|UTILITY)$"
         AND NOT "ghost::build_options" IN_LIST libraries)
        message(SEND_ERROR "${target} が ghost::build_options をリンクしていない。"
                           "cmake/GhostModule.cmake の関数で作る")
      endif()
    endforeach()
  endwhile()

  # CONFIGURE_DEPENDS: ファイルを足したあとのビルドでも、configure からやり直して検査する
  file(GLOB_RECURSE test_sources CONFIGURE_DEPENDS
       "${PROJECT_SOURCE_DIR}/libs/*.test.cpp")
  get_property(registered GLOBAL PROPERTY GHOST_UNIT_TEST_SOURCES)
  list(REMOVE_ITEM test_sources ${registered})
  foreach(source IN LISTS test_sources)
    message(SEND_ERROR "${source} が ghost_add_unit_test に登録されていない")
  endforeach()
endfunction()
