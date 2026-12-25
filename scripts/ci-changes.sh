#!/usr/bin/env bash
# PR で変えたファイルから、CI のどのジョブを動かすかを選び、cpp、test、containers、go の true か false を
# $GITHUB_OUTPUT に書く。PR 以外のイベントと、差分を PR の変更とみなせないときは、すべて true にする。
# .github/workflows/ の ci-cpp.yaml と ci-go.yaml から呼ぶ。手元では使わない。
# ci-lint.yaml には、lint の true か false を渡す。
# 使い方: scripts/ci-changes.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/ci-changes.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# cpp: ci-cpp の lint
# test: ci-cpp の test-asan、test-tsan
# containers: ci-cpp の containers
# lint: ci-lint の lint
# go: ci-go の lint、test、generate
cpp=false
test=false
containers=false
lint=false
go=false

select_all() {
  echo "すべて動かす: $1"
  cpp=true
  test=true
  containers=true
  lint=true
  go=true
}

# 変えたファイル $1 を読むかもしれないジョブを true にする。
# 並べるのは、ジョブが読まないと分かっているファイル。どこにもないファイルは、すべてのジョブを動かす。
# ジョブや、ジョブが読むファイルを足したら、この一覧を見直す。case の * は / にも当たる
select_for() {
  select_lint "$1"

  # ci-cpp と ci-go のどのジョブも読まない
  case "$1" in
    *.md | docs/* | .claude/* | .gitignore | .env.example) return 0 ;;
    .github/ISSUE_TEMPLATE/* | .github/PULL_REQUEST_TEMPLATE/*) return 0 ;;
    .github/workflows/ci-lint.yaml | scripts/install-lint-tools.sh) return 0 ;;
    .github/claude/* | .github/workflows/claude-*.yaml | .github/actionlint.yaml) return 0 ;;
    scripts/verify-latency.sh) return 0 ;;
  esac

  # Go のジョブが読まない
  case "$1" in
    libs/* | tests/* | cmake/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | Dockerfile | .dockerignore | compose.yaml) ;;
    .github/workflows/ci-cpp.yaml) ;;
    scripts/toolchain-run.sh | scripts/build.sh | scripts/format.sh | scripts/tidy.sh) ;;
    scripts/ci-tidy.sh | scripts/ci-toolchain-image.sh) ;;
    scripts/db-load.sh | scripts/db-up.sh | scripts/server-check.sh) ;;
    scripts/test-unit.sh | scripts/test-integration.sh | scripts/test-db.sh | scripts/test-scenario.sh) ;;
    *) go=true ;;
  esac

  # C++ のジョブがどれも読まない
  case "$1" in
    .golangci.yaml | .tool-versions | .github/workflows/ci-go.yaml) return 0 ;;
    scripts/install-golangci-lint.sh | scripts/db-gen-check.sh) return 0 ;;
  esac

  # 書式と静的解析が読まない
  case "$1" in
    db/* | tools/* | compose.yaml | tests/scenario/compose.yaml) ;;
    scripts/build.sh | scripts/test-unit.sh | scripts/test-integration.sh | scripts/test-db.sh) ;;
    scripts/test-scenario.sh) ;;
    scripts/db-gen.sh | scripts/db-up.sh | scripts/db-load.sh | scripts/server-check.sh) ;;
    *) cpp=true ;;
  esac

  # サニタイザー付きのテストが読まない
  case "$1" in
    .clang-format | .clang-tidy) ;;
    scripts/format.sh | scripts/tidy.sh | scripts/ci-tidy.sh | scripts/server-check.sh | scripts/db-up.sh) ;;
    tools/sqlgen/*_test.go | tools/sqlgen/testdata/*) ;;
    *) test=true ;;
  esac

  # サーバーのイメージと PostgreSQL の確認が読まない
  case "$1" in
    tests/* | libs/*.test.cpp | .clang-format | .clang-tidy) ;;
    scripts/format.sh | scripts/tidy.sh | scripts/build.sh | scripts/toolchain-run.sh) ;;
    scripts/ci-tidy.sh | scripts/ci-toolchain-image.sh) ;;
    scripts/test-unit.sh | scripts/test-integration.sh | scripts/test-db.sh | scripts/test-scenario.sh) ;;
    tools/sqlgen/*_test.go | tools/sqlgen/testdata/*) ;;
    *) containers=true ;;
  esac
}

# シェルと workflow の検査が読むかもしれないファイルなら、lint を true にする
select_lint() {
  case "$1" in
    *.sh) lint=true ;;
    *.md | docs/* | .claude/* | .gitignore | .env.example) ;;
    libs/* | tests/* | cmake/* | db/* | tools/* | CMakeLists.txt | CMakePresets.json) ;;
    .clang-format | .clang-tidy | .golangci.yaml | .tool-versions) ;;
    Dockerfile | .dockerignore | compose.yaml) ;;
    *) lint=true ;;
  esac
}

select_from_diff() {
  local path count=0

  # PR の HEAD は、base に PR を取り込んだマージコミット。HEAD がないときは、ここで失敗にする
  git rev-parse --quiet --verify 'HEAD^{commit}' >/dev/null
  if ! git rev-parse --quiet --verify 'HEAD^2' >/dev/null; then
    select_all "HEAD がマージコミットではない"
    return 0
  fi

  # パイプや <() で読むと、git diff が失敗しても 0 件に見えるので、ファイルに書いてから読む。
  # --no-renames: 移動元のパスも数える
  changed_file="$(mktemp)"
  trap 'rm -f "$changed_file"' EXIT
  git diff --name-only --no-renames -z 'HEAD^1' HEAD >"$changed_file"

  echo "変えたファイル:"
  while IFS= read -r -d '' path; do
    count=$((count + 1))
    # 改行を含む名前で、ログの行の先頭に workflow のコマンドを書かせない
    printf -- '- %s\n' "${path//[$'\r\n']/?}"
    select_for "$path"
  done <"$changed_file"

  if [ "$count" -eq 0 ]; then
    select_all "変えたファイルが 0 件"
  fi
}

if [ "$GITHUB_EVENT_NAME" = pull_request ]; then
  select_from_diff
else
  select_all "イベントが pull_request ではない"
fi

result="cpp=$cpp
test=$test
containers=$containers
lint=$lint
go=$go"
echo "結果:"
echo "$result"
echo "$result" >>"$GITHUB_OUTPUT"
