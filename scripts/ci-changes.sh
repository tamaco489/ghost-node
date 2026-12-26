#!/usr/bin/env bash
# 変えたファイルから、CI のどのジョブとテストを動かすかを選ぶ。
# 結果は $GITHUB_OUTPUT に書く。
# 実行の概要 ($GITHUB_STEP_SUMMARY) には、次の 2 つを出す。
#   選んだもの
#   テストをすべて動かす原因のファイル
# main への push では、文書だけを変えたときに、文書を読む検査だけを動かす。
# ほかのファイルも変えた push と、ほかのイベントでは、すべてを動かす。
# 差分を PR や push の変更とみなせないときも、すべてを動かす。
# push では、前の push のコミットを環境変数 PUSH_BEFORE で渡す。
# .github/workflows/ の ci-cpp.yaml、ci-go.yaml、ci-lint.yaml から呼ぶ。
# 選び方を確かめるために、次のスクリプトも呼ぶ。
#   scripts/ci-changes-test.sh
#   scripts/ci-replay.sh
# 選び方を変えたら、scripts/ci-changes-test.sh の期待の表も直す。
# 使い方: scripts/ci-changes.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/ci-changes.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."
# shellcheck source=scripts/ci-lib.sh
source scripts/ci-lib.sh

# どれも true か false。
# cpp: ci-cpp の format、tidy、lint (C++ の書式と静的解析)。
# unit: ci-cpp の ASan の単体テスト。
# integration: ci-cpp の ASan の結合テスト。
# tsan: ci-cpp の TSan の単体テスト。
# image: ci-cpp の containers。
# server_check: false なら、containers はサーバーのイメージのビルドだけにする。
# ci: ci-cpp の selection。
# go: ci-go の lint、test、generate。
# lint: ci-lint の lint (シェルと workflow の静的解析、フックの試験)。
# api: ci-lint の api。
# yaml: ci-lint の yaml
cpp=false
unit=false
integration=false
tsan=false
image=false
server_check=false
ci=false
go=false
lint=false
api=false
yaml=false

# 変えたモジュール (空白区切り)。tested_modules は、テストだけを変えたもの
modules=""
tested_modules=""
# true なら、モジュールで絞らずに、すべてのテストを動かす
all_unit=false
all_integration=false
all_tsan=false

# すべてのテストを動かす原因。1 行に 1 つ
reasons=""

# 変えた、CI の動かし方のファイル (is_ci_runner)。概要に出す形で、1 行に 1 つ
runners=""
# シナリオテストのコードを変えたら true
scenario_changed=false
# true なら、小さいモジュールで、動くことだけを確かめる
smoke=false
# そのモジュールと、テストがあることを確かめるファイル。
# テストがないと、scripts/test-labeled.sh は何も動かさずに成功する
smoke_unit="metrics:test"
smoke_unit_source=libs/metrics/src/metrics.test.cpp
smoke_integration="db:test"
smoke_integration_source=libs/db/src/connection.integration.test.cpp

add_reason() {
  reasons="$reasons- $1"$'\n'
}

select_all() {
  add_reason "$1"
  cpp=true
  select_all_tests
  image=true
  server_check=true
  ci=true
  go=true
  lint=true
  api=true
  yaml=true
}

select_all_tests() {
  all_unit=true
  all_integration=true
  all_tsan=true
}

# 変えたファイル $1 で結果が変わりうるテストを選ぶ。
# モジュールに割り当てられなければ、すべてを選ぶ
select_tests() {
  local module
  case "$1" in
    # シナリオテストだけが読む。main だけで動く
    tests/scenario/compose.yaml | tools/* | db/master/*) return 0 ;;
    tests/scenario/*)
      scenario_changed=true
      return 0
      ;;
    scripts/test-scenario.sh | scripts/db-*.sh) return 0 ;;
    # 定義とサーバーの照合だけが読む。main だけで動く
    tests/api/* | scripts/test-api.sh) return 0 ;;
    # 道具のイメージとテストが読まない
    .clang-format | .clang-tidy | .dockerignore) return 0 ;;
    scripts/format.sh | scripts/tidy.sh | scripts/tidy-*.sh) return 0 ;;
    scripts/ci-tidy.sh | scripts/ci-lib.sh) return 0 ;;
    scripts/server-check.sh | scripts/ci-server-image.sh) return 0 ;;
    # DB につなぐテストだけが読む
    db/schema/* | compose.yaml | scripts/test-db.sh)
      add_reason "結合テスト: \`$printable\`"
      all_integration=true
      return 0
      ;;
    libs/CMakeLists.txt)
      set_listed_modules
      if [ -n "$listed_modules" ]; then
        modules="$modules $listed_modules"
        return 0
      fi
      ;;
  esac

  if is_ci_runner "$1"; then
    runners="$runners- すべてのテスト: \`$printable\`"$'\n'
    return 0
  fi

  if [[ ! "$1" =~ ^libs/([a-z0-9_]+)/ ]]; then
    add_reason "すべてのテスト: \`$printable\`"
    select_all_tests
    return 0
  fi
  module="${BASH_REMATCH[1]}"
  case "$1" in
    # テスト用のヘッダーは、src/ に test_ で始まる名前で置く
    *.test.cpp | libs/*/src/test_*.hpp) tested_modules="$tested_modules $module" ;;
    *) modules="$modules $module" ;;
  esac
}

# CI の動かし方のファイルを変えたときの、テストの範囲を決める。
# ほかに、テストの結果を変えうるファイルがなければ、小さいモジュールにする。
# あれば、すべてのテストを動かす。
# すべての変更を select_tests に渡したあとに呼ぶ
settle_runners() {
  if [ -z "$runners" ]; then
    return 0
  fi
  if [ -z "$modules$tested_modules" ] && [ "$scenario_changed" = false ] &&
    [ "$all_unit$all_integration$all_tsan" = falsefalsefalse ] &&
    [ -f "$smoke_unit_source" ] && [ -f "$smoke_integration_source" ]; then
    smoke=true
    return 0
  fi
  reasons="$reasons$runners"
  select_all_tests
}

# 変えたファイル $1 を読むかもしれないジョブを true にする。
# 並べるのは、ジョブが読まないと分かっているファイル。
# どこにもないファイルは、ほぼすべてのジョブを動かす。
# 動かさないのは、YAML の検査 (yaml) と、選び方の確認 (ci) だけ。
# ジョブや、ジョブが読むファイルを足したら、この一覧を見直す。
# case の * は / にも当たる
select_for() {
  select_shell_lint "$1"
  select_api "$1"
  select_yaml "$1"

  # ci-cpp と ci-go のどのジョブも読まない
  if is_document "$1"; then
    return 0
  fi
  case "$1" in
    # 静的解析が正しく失敗するかを、ci-cpp の format で確かめる
    scripts/verify-range-for.sh | scripts/verify-range-for.cpp)
      cpp=true
      return 0
      ;;
    .github/workflows/claude-*.yaml | .github/actionlint.yaml) return 0 ;;
    scripts/verify-*.sh | scripts/verify-*.js | scripts/verify-*.cpp | scripts/install-lint-tools.sh) return 0 ;;
    scripts/api-check.sh | scripts/api-check-*.py | scripts/api-check-requirements.txt) return 0 ;;
    .yamllint.yaml | scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) return 0 ;;
  esac

  # 選び方と、レシピのファイルを読めるかの確認
  case "$1" in
    # just/ のこの 2 つには、PR の CI が呼ばないレシピだけを置く。
    # ci-same-seed.yaml は、手動でだけ動く
    scripts/ci-changes.sh | scripts/ci-changes-test.sh | scripts/ci-replay.sh | \
      just/local.just | just/verify.just | \
      .github/workflows/ci-lint.yaml | .github/workflows/ci-same-seed.yaml)
      ci=true
      return 0
      ;;
    scripts/ci-*.sh | scripts/install-just.sh | justfile | just/*) ci=true ;;
    .github/workflows/ci-*.yaml | .github/workflows/actions.lock) ci=true ;;
  esac

  # Go のジョブが読まない
  case "$1" in
    libs/* | tests/* | cmake/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | Dockerfile | .dockerignore | compose.yaml) ;;
    .github/workflows/ci-cpp.yaml) ;;
    scripts/toolchain-run.sh | scripts/build.sh | scripts/format.sh | scripts/tidy.sh) ;;
    scripts/tidy-*.sh | scripts/ci-tidy.sh | scripts/ci-lib.sh | scripts/ci-toolchain-image.sh) ;;
    scripts/db-load.sh | scripts/db-up.sh | scripts/server-check.sh | scripts/test-*.sh) ;;
    scripts/ci-server-image.sh) ;;
    *) go=true ;;
  esac

  # C++ のジョブがどれも読まない
  case "$1" in
    .golangci.yaml | .tool-versions | .github/workflows/ci-go.yaml) return 0 ;;
    scripts/install-golangci-lint.sh | scripts/db-gen-check.sh) return 0 ;;
  esac

  if ! cpp_lint_ignores "$1"; then
    cpp=true
  fi

  select_tests "$1"

  # サーバーのイメージと PostgreSQL の確認が読まない
  case "$1" in
    tests/* | *.test.cpp | libs/*/src/test_*.hpp | .clang-format | .clang-tidy) ;;
    # BUILD_TESTING が OFF なら、libs/CMakeLists.txt が読み込まない
    libs/test_support/*) ;;
    scripts/format.sh | scripts/tidy.sh | scripts/tidy-*.sh | scripts/build.sh) ;;
    scripts/toolchain-run.sh) ;;
    scripts/ci-tidy.sh | scripts/ci-lib.sh | scripts/ci-toolchain-image.sh | scripts/test-*.sh) ;;
    tools/sqlgen/*_test.go | tools/sqlgen/testdata/* | tools/sqlgen/internal/*/testdata/*) ;;
    tools/sqlgen/internal/testutil/*) ;;
    # イメージのビルドだけが読む
    libs/* | cmake/* | CMakeLists.txt | CMakePresets.json) image=true ;;
    *)
      image=true
      server_check=true
      ;;
  esac
}

# シェルと workflow の検査か、フックの試験が読むかもしれないファイルなら、
# lint を true にする
select_shell_lint() {
  # .claude/ と docs/ のシェルと、フックは、文書より先に当てる
  if [[ "$1" == *.sh || "$1" == .claude/hooks/* ]]; then
    lint=true
    return 0
  fi
  if is_document "$1"; then
    return 0
  fi
  case "$1" in
    libs/* | tests/* | cmake/* | db/* | tools/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | .golangci.yaml | .tool-versions) ;;
    Dockerfile | .dockerignore | compose.yaml | just/local.just | just/verify.just) ;;
    scripts/verify-*.js | scripts/verify-*.cpp) ;;
    scripts/api-check-*.py | scripts/api-check-requirements.txt) ;;
    .yamllint.yaml | scripts/yaml-lint-requirements.txt) ;;
    *) lint=true ;;
  esac
}

# API の定義の検査が読むかもしれないファイルなら、api を true にする
select_api() {
  # 定義は docs/ にあるので、文書より先に当てる。
  # main.cpp は、エンドポイントの登録を定義と比べる
  case "$1" in
    docs/api/*.openapi.yaml | libs/app/src/main.cpp)
      api=true
      return 0
      ;;
  esac
  if is_document "$1"; then
    return 0
  fi
  case "$1" in
    libs/* | tests/* | cmake/* | db/* | tools/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | .golangci.yaml | .tool-versions) ;;
    Dockerfile | .dockerignore | compose.yaml | just/local.just | just/verify.just) ;;
    .github/actionlint.yaml | .github/workflows/claude-*.yaml) ;;
    .github/workflows/ci-cpp.yaml | .github/workflows/ci-go.yaml | .github/workflows/ci-same-seed.yaml) ;;
    scripts/verify-*.sh | scripts/verify-*.js | scripts/verify-*.cpp | scripts/db-*.sh | scripts/test-*.sh) ;;
    scripts/build.sh | scripts/format.sh | scripts/tidy.sh | scripts/toolchain-run.sh) ;;
    scripts/tidy-*.sh | scripts/heavy.sh | scripts/server-check.sh) ;;
    scripts/ci-changes.sh | scripts/ci-lib.sh | scripts/ci-changes-test.sh) ;;
    scripts/ci-replay.sh | scripts/ci-tidy.sh | scripts/ci-server-image.sh) ;;
    scripts/ci-toolchain-image.sh | scripts/install-golangci-lint.sh | scripts/install-lint-tools.sh) ;;
    .yamllint.yaml | scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) ;;
    *) api=true ;;
  esac
}

# YAML の検査が読むファイルなら、yaml を true にする。
# 対象は名前で決まり、ほかに読むものも増えない。
# そのため、この関数だけは、読むファイルを並べる。
# scripts/yaml-lint.sh が読むものを足したら、ここにも足す
select_yaml() {
  case "$1" in
    # .yamllint.yaml と workflow も当たる
    *.yaml | *.yml | *.clang-format | *.clang-tidy) yaml=true ;;
    scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) yaml=true ;;
    just/local.just | just/verify.just) ;;
    scripts/install-just.sh | justfile | just/*) yaml=true ;;
  esac
}

# 変えたファイルの一覧を、一時ファイル changed_file に書く。
# パイプや <() で読むと、git diff が失敗しても 0 件に見える
write_changes() {
  changed_file="$(mktemp)"
  trap 'rm -f "$changed_file"' EXIT
  write_changed_files "$changed_file"
}

select_from_diff() {
  local path edited count=0

  # HEAD がないときは、ここで失敗にする
  git rev-parse --quiet --verify 'HEAD^{commit}' > /dev/null
  if ! git rev-parse --quiet --verify 'HEAD^2' > /dev/null; then
    select_all "HEAD がマージコミットではない"
    return 0
  fi

  write_changes

  echo "変えたファイル:"
  while IFS= read -r -d '' path; do
    count=$((count + 1))
    set_printable "$path"
    printf -- '- %s\n' "$printable"
    select_for "$path"
  done < "$changed_file"

  # 足したスクリプトと workflow の行が、期待の表にあるかを確かめる。
  # 消したものは、行が残っていないかを確かめる。
  # main に入る前に見つけるため
  edited="$(git diff --name-only --no-renames --diff-filter=AD 'HEAD^1' HEAD -- \
    scripts .github/workflows ':(exclude)scripts/verify-*.sh')"
  if [ -n "$edited" ]; then
    ci=true
  fi

  if [ "$count" -eq 0 ]; then
    select_all "変えたファイルが 0 件"
  fi
}

# main への push で、変えたファイルがすべて文書なら、それを読む検査だけを選ぶ。
# push の差分は、マージコミットと 1 つ目の親の差分で調べる。
# 親が前の push のコミットと違えば、ほかの変更も含むので、すべてを選ぶ
select_from_push() {
  local path parent count=0

  if [[ ! "${PUSH_BEFORE:-}" =~ ^[0-9a-f]{40}$ ]]; then
    select_all "前の push のコミットが分からない"
    return 0
  fi
  if ! git rev-parse --quiet --verify 'HEAD^2' > /dev/null; then
    select_all "HEAD がマージコミットではない"
    return 0
  fi
  parent="$(git rev-parse --verify 'HEAD^1')"
  if [ "$parent" != "$PUSH_BEFORE" ]; then
    select_all "マージコミットの親が、前の push のコミットではない"
    return 0
  fi

  write_changes

  while IFS= read -r -d '' path; do
    count=$((count + 1))
    set_printable "$path"
    # API の定義は docs/ にあるが、main だけで動くサーバーとの照合が読む
    if [[ "$path" == docs/api/*.openapi.yaml ]] || ! is_document "$path"; then
      select_all "文書ではないファイルを変えた push: \`$printable\`"
      return 0
    fi
    select_for "$path"
  done < "$changed_file"

  if [ "$count" -eq 0 ]; then
    select_all "変えたファイルが 0 件"
  fi
}

# テストに渡すモジュールを target_modules に入れる。
# 空なら、すべてを動かす。
# $1 が true ならすべて。
# $2 があれば、その中のモジュールだけにする。
# 「<モジュール>:test」は、そのモジュールのテストだけを動かす。
# 依存する側は動かさない
set_target_modules() {
  local module
  target_modules=""
  if [ "$1" = true ]; then
    return 0
  fi
  for module in $modules; do
    if [ -n "$2" ] && [[ " $2 " != *" $module "* ]]; then
      continue
    fi
    if [[ " $target_modules " != *" $module "* ]]; then
      target_modules="${target_modules:+$target_modules }$module"
    fi
  done
  for module in $tested_modules; do
    if [ -n "$2" ] && [[ " $2 " != *" $module "* ]]; then
      continue
    fi
    if [[ " $target_modules " != *" $module "* && " $target_modules " != *" $module:test "* ]]; then
      target_modules="${target_modules:+$target_modules }$module:test"
    fi
  done
}

select_jobs() {
  case "$GITHUB_EVENT_NAME" in
    pull_request) select_from_diff ;;
    push) select_from_push ;;
    *) select_all "イベントが pull_request でも push でもない" ;;
  esac
}

select_jobs
settle_runners

set_target_modules "$all_unit" ""
unit_modules="$target_modules"
if [ "$all_unit" = true ] || [ -n "$unit_modules" ]; then
  unit=true
fi
set_target_modules "$all_integration" ""
integration_modules="$target_modules"
if [ "$all_integration" = true ] || [ -n "$integration_modules" ]; then
  integration=true
fi
# ロックとスレッドを扱う土台だけ、TSan でも動かす
set_target_modules "$all_tsan" "server sim db"
tsan_modules="$target_modules"
if [ "$all_tsan" = true ] || [ -n "$tsan_modules" ]; then
  tsan=true
fi
if [ "$smoke" = true ]; then
  unit=true
  unit_modules="$smoke_unit"
  integration=true
  integration_modules="$smoke_integration"
  tsan=true
  tsan_modules="$smoke_unit"
fi
asan=false
if [ "$unit" = true ] || [ "$integration" = true ]; then
  asan=true
fi

result="cpp=$cpp
asan=$asan
unit=$unit
unit_modules=$unit_modules
integration=$integration
integration_modules=$integration_modules
tsan=$tsan
tsan_modules=$tsan_modules
image=$image
server_check=$server_check
ci=$ci
go=$go
lint=$lint
api=$api
yaml=$yaml"
echo "結果:"
echo "$result"
echo "$result" >> "$GITHUB_OUTPUT"

# 概要の 1 行。$1: 名前、$2: 動かすか、$3: モジュール
summary_row() {
  local scope="-"
  if [ "$2" = true ]; then
    scope="${3:-すべて}"
  fi
  echo "| $1 | $scope |"
}

image_scope="イメージのビルドだけ"
if [ "$server_check" = true ]; then
  image_scope=""
fi

{
  echo "### 動かす検査"
  echo
  echo "| 検査 | 範囲 |"
  echo "| --- | --- |"
  summary_row "C++ の書式と静的解析" "$cpp" "動かす (範囲は、そのジョブの概要)"
  summary_row "単体テスト (ASan)" "$unit" "$unit_modules"
  summary_row "結合テスト (ASan)" "$integration" "$integration_modules"
  summary_row "単体テスト (TSan)" "$tsan" "$tsan_modules"
  summary_row "サーバーのイメージと PostgreSQL" "$image" "$image_scope"
  summary_row "ジョブの選び方" "$ci" ""
  summary_row "Go" "$go" ""
  summary_row "シェルと workflow の静的解析、フックの試験" "$lint" ""
  summary_row "API の定義の形式と一覧" "$api" ""
  summary_row "YAML の静的解析" "$yaml" ""
  if [ "$smoke" = true ]; then
    echo
    echo "C++ のコードとビルドの設定を変えていないので、小さいモジュールで、動くことだけを確かめる。"
  fi
  if [ -n "$reasons" ]; then
    echo
    echo "テストを絞らずに、すべて動かす原因:"
    echo
    echo "$reasons"
  fi
} >> "$GITHUB_STEP_SUMMARY"
