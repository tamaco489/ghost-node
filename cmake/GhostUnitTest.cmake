# GoogleTest の取得と、テストを登録する関数。
# 登録するのは、モジュールの単体テスト、結合テスト、シナリオテスト。

if(BUILD_TESTING)
  include(FetchContent)
  include(GoogleTest)

  set(INSTALL_GTEST OFF)

  # 登録したテストの一覧。1 行が「<ラベル> <ターゲット>」になる。
  # scripts/test-labeled.sh が読む
  set(ghost_test_list "${PROJECT_BINARY_DIR}/ghost_tests.txt")
  file(WRITE "${ghost_test_list}" "")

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

# ghost_add_unit_test と ghost_add_integration_test の共通の処理。
# 直接は呼ばない。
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
  # モジュールの実装と同じく、src/ を起点に非公開のヘッダーを読めるようにする
  target_include_directories(${target} PRIVATE src)
  target_link_libraries(
    ${target} PRIVATE ghost::${module} ghost::build_options GTest::gtest_main
                      ${arg_LIBS})
  # TIMEOUT: 終わらない待ちを早く見つける。既定は 1500 秒
  # --gtest_fail_if_no_test_linked: テストが 0 件なら失敗させる。
  # ビルドの最後に、テストの一覧を取るときに確かめる
  # LABELS: ターゲットの名前も付け、実行ファイルごとに選べるようにする。
  # gtest_discover_tests がリストを 1 回展開するので、; を \ で守る
  file(APPEND "${ghost_test_list}" "${label} ${target}\n")
  gtest_discover_tests(
    ${target}
    DISCOVERY_EXTRA_ARGS --gtest_fail_if_no_test_linked
    PROPERTIES LABELS "${label}\\;${target}" TIMEOUT 120)
endfunction()

# モジュールの単体テストの実行ファイル ghost_<モジュール>_test を作る。
# CTest のラベル unit で登録する。モジュールごとに 1 回だけ呼ぶ。
# TEST が 1 件もなければ、ビルドが失敗する。
# 使い方:
#   ghost_add_unit_test(<モジュール> SOURCES <ソース>... [LIBS <ターゲット>...])
# テストだけが使う依存は LIBS に書く。
# モジュールの target_link_libraries には足さない。
# 例:
#   ghost_add_unit_test(foo SOURCES src/foo.test.cpp
#                       LIBS ghost::bar GTest::gmock)
function(ghost_add_unit_test module)
  ghost_add_labeled_test(
    ${module} ghost_${module}_test unit
    "(^|/)[^./]+\\.test\\.cpp$" ${ARGN})
endfunction()

# DB が要る結合テストの実行ファイル ghost_<モジュール>_integration_test を作る。
# CTest のラベル integration で登録する。
# 決まりと使い方は ghost_add_unit_test と同じ。
# ソースの名前は <名前>.integration.test.cpp にする。
# 実行ファイルは、scripts/test-db.sh が動かす。
function(ghost_add_integration_test module)
  ghost_add_labeled_test(
    ${module} ghost_${module}_integration_test integration
    "\\.integration\\.test\\.cpp$" ${ARGN})
endfunction()

# シナリオテストの実行ファイル ghost_scenario_test を作る。
# CTest のラベル scenario で登録する。tests/scenario/ から 1 回だけ呼ぶ。
# このテストは、動いているサーバーに HTTP でリクエストを送る。
# SOURCES には、main と共通の部品も書く。scripts/test-scenario.sh が動かす。
# 使い方:
#   ghost_add_scenario_test(SOURCES <ソース>... [LIBS <ターゲット>...])
function(ghost_add_scenario_test)
  cmake_parse_arguments(PARSE_ARGV 0 arg "" "" "SOURCES;LIBS")
  if(arg_UNPARSED_ARGUMENTS OR NOT arg_SOURCES)
    message(FATAL_ERROR "使い方: ghost_add_scenario_test(SOURCES <ソース>... "
                        "[LIBS <ターゲット>...])")
  endif()

  foreach(source IN LISTS arg_SOURCES)
    # ghost_check_modules が、登録し忘れを見つけるのに使う
    cmake_path(ABSOLUTE_PATH source NORMALIZE)
    set_property(GLOBAL APPEND PROPERTY GHOST_TEST_SOURCES "${source}")
  endforeach()

  add_executable(ghost_scenario_test ${arg_SOURCES})
  target_include_directories(ghost_scenario_test PRIVATE .)
  target_link_libraries(ghost_scenario_test PRIVATE ghost::build_options
                                                    GTest::gtest ${arg_LIBS})
  # RESOURCE_LOCK: 並列に動かしても 1 本ずつにする。
  # 時刻や障害の設定が、サーバー全体に効くため
  # DOC: https://cmake.org/cmake/help/v3.31/prop_test/RESOURCE_LOCK.html
  gtest_discover_tests(
    ghost_scenario_test
    DISCOVERY_EXTRA_ARGS --gtest_fail_if_no_test_linked
    PROPERTIES LABELS scenario TIMEOUT 120 RESOURCE_LOCK ghost_server)
endfunction()
