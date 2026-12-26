#!/usr/bin/env bash
# PR で変えたファイルから、CI のどのジョブとテストを動かすかを選び、$GITHUB_OUTPUT に書く。
# 選んだものと、テストをすべて動かす原因のファイルを、実行の概要 ($GITHUB_STEP_SUMMARY) に出す。
# PR 以外のイベントと、差分を PR の変更とみなせないときは、すべてを動かす。
# .github/workflows/ の ci-cpp.yaml、ci-go.yaml、ci-lint.yaml から呼ぶ。
# scripts/ci-changes-test.sh と scripts/ci-replay.sh も、選び方を確かめるために呼ぶ。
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

# true か false。cpp: ci-cpp の lint
# unit、integration、tsan: ci-cpp の ASan の単体テスト、ASan の結合テスト、TSan の単体テスト
# image: ci-cpp の containers。server_check が false なら、サーバーのイメージのビルドだけにする
# ci: ci-cpp の selection
# go: ci-go の lint、test、generate
# lint: ci-lint の lint
# api: ci-lint の api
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

# 変えたファイル $1 で結果が変わりうるテストを選ぶ。モジュールに割り当てられなければ、すべてを選ぶ
select_tests() {
  local module
  case "$1" in
    # シナリオテストだけが読む。main だけで動く
    tests/scenario/* | tools/* | db/master/*) return 0 ;;
    scripts/test-scenario.sh | scripts/db-*.sh) return 0 ;;
    # 定義とサーバーの照合だけが読む。main だけで動く
    tests/api/* | scripts/test-api.sh) return 0 ;;
    # 道具のイメージとテストが読まない
    .clang-format | .clang-tidy | .clang-query | .dockerignore) return 0 ;;
    scripts/format.sh | scripts/tidy.sh | scripts/tidy-query.sh | scripts/ci-tidy.sh) return 0 ;;
    scripts/server-check.sh) return 0 ;;
    # DB につなぐテストだけが読む
    db/schema/* | compose.yaml | scripts/test-db.sh | scripts/test-integration.sh)
      add_reason "結合テスト: \`$printable\`"
      all_integration=true
      return 0
      ;;
    scripts/test-unit.sh)
      add_reason "単体テスト: \`$printable\`"
      all_unit=true
      all_tsan=true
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

# 変えたファイル $1 を読むかもしれないジョブを true にする。
# 並べるのは、ジョブが読まないと分かっているファイル。どこにもないファイルは、
# YAML の検査 (yaml) と、選び方の確認 (ci) を除くすべてのジョブを動かす。
# ジョブや、ジョブが読むファイルを足したら、この一覧を見直す。case の * は / にも当たる
select_for() {
  select_lint "$1"
  select_api "$1"
  select_yaml "$1"

  # ci-cpp と ci-go のどのジョブも読まない
  case "$1" in
    *.md | docs/* | .claude/* | .gitignore | .env.example) return 0 ;;
    .github/ISSUE_TEMPLATE/* | .github/PULL_REQUEST_TEMPLATE/*) return 0 ;;
    .github/claude/* | .github/workflows/claude-*.yaml | .github/actionlint.yaml) return 0 ;;
    scripts/verify-*.sh | scripts/verify-*.js | scripts/verify-*.cpp | scripts/install-lint-tools.sh) return 0 ;;
    scripts/api-check.sh | scripts/api-check-*.py | scripts/api-check-requirements.txt) return 0 ;;
    .yamllint.yaml | scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) return 0 ;;
  esac

  # 選び方と、justfile を読めるかの確認
  case "$1" in
    # verify.just には、PR と main への push で動く CI が呼ばないレシピだけを置く。
    # ci-same-seed.yaml は、手動でだけ動く
    scripts/ci-changes-test.sh | scripts/ci-replay.sh | verify.just | \
      .github/workflows/ci-lint.yaml | .github/workflows/ci-same-seed.yaml)
      ci=true
      return 0
      ;;
    scripts/ci-*.sh | scripts/install-just.sh | justfile) ci=true ;;
    .github/workflows/ci-*.yaml | .github/workflows/actions.lock) ci=true ;;
  esac

  # Go のジョブが読まない
  case "$1" in
    libs/* | tests/* | cmake/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | .clang-query | Dockerfile | .dockerignore | compose.yaml) ;;
    .github/workflows/ci-cpp.yaml) ;;
    scripts/toolchain-run.sh | scripts/build.sh | scripts/format.sh | scripts/tidy.sh) ;;
    scripts/tidy-query.sh | scripts/ci-tidy.sh | scripts/ci-toolchain-image.sh) ;;
    scripts/db-load.sh | scripts/db-up.sh | scripts/server-check.sh | scripts/test-*.sh) ;;
    *) go=true ;;
  esac

  # C++ のジョブがどれも読まない
  case "$1" in
    .golangci.yaml | .tool-versions | .github/workflows/ci-go.yaml) return 0 ;;
    scripts/install-golangci-lint.sh | scripts/db-gen-check.sh) return 0 ;;
  esac

  if ! lint_ignores "$1"; then
    cpp=true
  fi

  select_tests "$1"

  # サーバーのイメージと PostgreSQL の確認が読まない
  case "$1" in
    tests/* | *.test.cpp | libs/*/src/test_*.hpp | .clang-format | .clang-tidy | .clang-query) ;;
    scripts/format.sh | scripts/tidy.sh | scripts/tidy-query.sh | scripts/build.sh) ;;
    scripts/toolchain-run.sh) ;;
    scripts/ci-tidy.sh | scripts/ci-toolchain-image.sh | scripts/test-*.sh) ;;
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

# シェルと workflow の検査が読むかもしれないファイルなら、lint を true にする
select_lint() {
  case "$1" in
    *.sh) lint=true ;;
    *.md | docs/* | .claude/* | .gitignore | .env.example) ;;
    libs/* | tests/* | cmake/* | db/* | tools/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | .clang-query | .golangci.yaml | .tool-versions) ;;
    Dockerfile | .dockerignore | compose.yaml | verify.just | scripts/verify-*.js | scripts/verify-*.cpp) ;;
    scripts/api-check-*.py | scripts/api-check-requirements.txt) ;;
    .yamllint.yaml | scripts/yaml-lint-requirements.txt) ;;
    .github/claude/* | .github/ISSUE_TEMPLATE/* | .github/PULL_REQUEST_TEMPLATE/*) ;;
    *) lint=true ;;
  esac
}

# API の定義の検査が読むかもしれないファイルなら、api を true にする
select_api() {
  case "$1" in
    docs/api/*.openapi.yaml) api=true ;;
    # エンドポイントの登録を、定義の一覧と比べる
    libs/app/src/main.cpp) api=true ;;
    *.md | docs/* | .claude/* | .gitignore | .env.example) ;;
    libs/* | tests/* | cmake/* | db/* | tools/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | .clang-query | .golangci.yaml | .tool-versions) ;;
    Dockerfile | .dockerignore | compose.yaml | verify.just) ;;
    .github/claude/* | .github/ISSUE_TEMPLATE/* | .github/PULL_REQUEST_TEMPLATE/*) ;;
    .github/actionlint.yaml | .github/workflows/claude-*.yaml) ;;
    .github/workflows/ci-cpp.yaml | .github/workflows/ci-go.yaml | .github/workflows/ci-same-seed.yaml) ;;
    scripts/verify-*.sh | scripts/verify-*.js | scripts/verify-*.cpp | scripts/db-*.sh | scripts/test-*.sh) ;;
    scripts/build.sh | scripts/format.sh | scripts/tidy.sh | scripts/toolchain-run.sh) ;;
    scripts/tidy-query.sh | scripts/heavy.sh | scripts/server-check.sh) ;;
    scripts/ci-changes-test.sh | scripts/ci-replay.sh | scripts/ci-tidy.sh) ;;
    scripts/ci-toolchain-image.sh | scripts/install-golangci-lint.sh | scripts/install-lint-tools.sh) ;;
    .yamllint.yaml | scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) ;;
    *) api=true ;;
  esac
}

# YAML の検査が読むファイルなら、yaml を true にする。対象は名前で決まり、ほかに読むものも増えないので、
# この関数だけは、読むファイルを並べる。scripts/yaml-lint.sh が読むものを足したら、ここにも足す
select_yaml() {
  case "$1" in
    # .yamllint.yaml と workflow も当たる
    *.yaml | *.yml | *.clang-format | *.clang-tidy) yaml=true ;;
    scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) yaml=true ;;
    scripts/ci-changes.sh | scripts/ci-lib.sh | scripts/install-just.sh | justfile) yaml=true ;;
  esac
}

select_from_diff() {
  local path added count=0

  # HEAD がないときは、ここで失敗にする
  git rev-parse --quiet --verify 'HEAD^{commit}' > /dev/null
  if ! git rev-parse --quiet --verify 'HEAD^2' > /dev/null; then
    select_all "HEAD がマージコミットではない"
    return 0
  fi

  # パイプや <() で読むと、git diff が失敗しても 0 件に見えるので、ファイルに書いてから読む
  changed_file="$(mktemp)"
  trap 'rm -f "$changed_file"' EXIT
  write_changed_files "$changed_file"

  echo "変えたファイル:"
  while IFS= read -r -d '' path; do
    count=$((count + 1))
    set_printable "$path"
    printf -- '- %s\n' "$printable"
    select_for "$path"
  done < "$changed_file"

  # 足したスクリプトと workflow の行が期待の表にあるかを、main に入る前に確かめる
  added="$(git diff --name-only --no-renames --diff-filter=A 'HEAD^1' HEAD -- \
    scripts .github/workflows ':(exclude)scripts/verify-*.sh')"
  if [ -n "$added" ]; then
    ci=true
  fi

  if [ "$count" -eq 0 ]; then
    select_all "変えたファイルが 0 件"
  fi
}

# テストに渡すモジュールを target_modules に入れる。空なら、すべてを動かす。
# $1 が true ならすべて。$2 があれば、その中のモジュールだけにする。
# 「<モジュール>:test」は、そのモジュールのテストだけを動かし、依存する側を動かさない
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

if [ "$GITHUB_EVENT_NAME" = pull_request ]; then
  select_from_diff
else
  select_all "イベントが pull_request ではない"
fi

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

{
  echo "### 動かす検査"
  echo
  echo "| 検査 | 範囲 |"
  echo "| --- | --- |"
  summary_row "C++ の書式と静的解析" "$cpp" "動かす (範囲は、そのジョブの概要)"
  summary_row "単体テスト (ASan)" "$unit" "$unit_modules"
  summary_row "結合テスト (ASan)" "$integration" "$integration_modules"
  summary_row "単体テスト (TSan)" "$tsan" "$tsan_modules"
  if [ "$server_check" = true ]; then
    summary_row "サーバーのイメージと PostgreSQL" "$image" ""
  else
    summary_row "サーバーのイメージと PostgreSQL" "$image" "イメージのビルドだけ"
  fi
  summary_row "ジョブの選び方" "$ci" ""
  summary_row "Go" "$go" ""
  summary_row "シェルと workflow の静的解析" "$lint" ""
  summary_row "API の定義の形式と一覧" "$api" ""
  summary_row "YAML の静的解析" "$yaml" ""
  if [ -n "$reasons" ]; then
    echo
    echo "テストを絞らずに、すべて動かす原因:"
    echo
    echo "$reasons"
  fi
} >> "$GITHUB_STEP_SUMMARY"
