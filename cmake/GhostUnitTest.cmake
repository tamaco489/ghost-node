# GoogleTest の取得と、モジュールの単体テストと結合テストを登録する関数。

if(BUILD_TESTING)
  include(FetchContent)
  include(GoogleTest)

  set(INSTALL_GTEST OFF)

  # SYSTEM: 自分たちの警告を、GoogleTest のヘッダーにかけない
  # DOC: https://github.com/google/googletest/releases/tag/v1.18.0
  FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/releases/download/v1.18.0/googletest-1.18.0.tar.gz
    URL_HASH
      SHA256=6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5
    SYSTEM EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(googletest)

  # サニタイザーは、計装していないコードが混ざると誤検出や見落としが起きる。
  # 警告はかけず、サニタイザーだけを GoogleTest にも付ける
  # DOC: https://clang.llvm.org/docs/ThreadSanitizer.html
  foreach(target IN ITEMS gtest gtest_main gmock gmock_main)
    target_compile_options(${target} PRIVATE ${ghost_sanitizer_flags})
  endforeach()
endif()

# ghost_add_unit_test と ghost_add_integration_test の共通の処理。直接は呼ばない。
# 名前が pattern に合わないソースは、登録する関数を間違えているので失敗にする。
function(ghost_add_labeled_test module target label pattern)
  cmake_parse_arguments(PARSE_ARGV 4 arg "" "" "SOURCES;LIBS")
  if(arg_UNPARSED_ARGUMENTS OR NOT arg_SOURCES)
    message(FATAL_ERROR "使い方: ghost_add_${label}_test(<モジュール> SOURCES <ソース>... "
                        "[LIBS <ターゲット>...])")
  endif()

  foreach(source IN LISTS arg_SOURCES)
    if(NOT source MATCHES "${pattern}")
      message(FATAL_ERROR "${source} は ghost_add_${label}_test に登録できない。"
                          "結合テストの名前だけを <名前>.integration.test.cpp にする")
    endif()
    # ghost_check_modules が、登録し忘れを見つけるのに使う
    cmake_path(ABSOLUTE_PATH source NORMALIZE)
    set_property(GLOBAL APPEND PROPERTY GHOST_TEST_SOURCES "${source}")
  endforeach()

  if(NOT BUILD_TESTING)
    return()
  endif()

  add_executable(${target} ${arg_SOURCES})
  # モジュールの実装と同じように、src/ を起点に非公開のヘッダーを読めるようにする
  target_include_directories(${target} PRIVATE src)
  target_link_libraries(
    ${target} PRIVATE ghost::${module} ghost::build_options GTest::gtest_main
                      ${arg_LIBS})
  # TIMEOUT: 終わらない待ちを早く見つける。既定は 1500 秒
  # --gtest_fail_if_no_test_linked: ビルドの最後にテストの一覧を取るとき、0 件なら失敗させる
  gtest_discover_tests(
    ${target}
    DISCOVERY_EXTRA_ARGS --gtest_fail_if_no_test_linked
    PROPERTIES LABELS ${label} TIMEOUT 120)
endfunction()

# モジュールの単体テストの実行ファイル ghost_<モジュール>_test を作り、
# CTest のラベル unit で登録する。モジュールごとに 1 回だけ呼ぶ。
# TEST が 1 件もなければ、ビルドが失敗する。
# 使い方:
#   ghost_add_unit_test(<モジュール> SOURCES <ソース>... [LIBS <ターゲット>...])
# テストだけが使う依存は LIBS に書く。モジュールの target_link_libraries には足さない。
#   例: ghost_add_unit_test(foo SOURCES src/foo.test.cpp LIBS ghost::bar GTest::gmock)
function(ghost_add_unit_test module)
  ghost_add_labeled_test(
    ${module} ghost_${module}_test unit
    "(^|/)[^./]+\\.test\\.cpp$" ${ARGN})
endfunction()

# DB が要る結合テストの実行ファイル ghost_<モジュール>_integration_test を作り、
# CTest のラベル integration で登録する。決まりと使い方は ghost_add_unit_test と同じ。
# ソースの名前は <名前>.integration.test.cpp にする。scripts/test-db.sh が動かす。
function(ghost_add_integration_test module)
  ghost_add_labeled_test(
    ${module} ghost_${module}_integration_test integration
    "\\.integration\\.test\\.cpp$" ${ARGN})
endfunction()
