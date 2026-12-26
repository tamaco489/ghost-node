# shellcheck shell=bash
# PR の差分と、変えたファイルの分類の、共通の関数。
# scripts/ci-changes.sh と scripts/ci-tidy.sh が、リポジトリの直下に移ってから読み込む。
# 使い方: source scripts/ci-lib.sh

# 変えたファイルのパスを、NUL 区切りでファイル $1 に書く。
# PR の HEAD は、base に PR を取り込んだマージコミット。先に確かめておく
write_changed_files() {
  # --no-renames: 移動元のパスも数える
  git diff --name-only --no-renames -z 'HEAD^1' HEAD > "$1"
}

# ログと概要に出せる形のパスを printable に入れる。パスは外から来る値なので、改行や Markdown、
# workflow のコマンドとして読まれる文字を ? に変える
set_printable() {
  local LC_ALL=C pattern='[^A-Za-z0-9_./-]'
  # shellcheck disable=SC2034 # 読み込んだ側が使う
  printable="${1//$pattern/?}"
}

# libs/CMakeLists.txt の差分を調べ、add_subdirectory(<モジュール>) の行だけを変えていれば、
# そのモジュールを空白区切りで listed_modules に入れる。ほかの行も変えていれば、空にする。
# コメントと空行の変更は数えない
set_listed_modules() {
  local diff line in_hunk=false
  local blank='^[+-][[:space:]]*(#.*)?$'
  local module='^[+-]add_subdirectory\(([a-z0-9_]+)\)$'
  listed_modules=""
  diff="$(git diff --no-color --no-ext-diff --unified=0 'HEAD^1' HEAD -- libs/CMakeLists.txt)"
  while IFS= read -r line; do
    if [[ "$line" == @@* ]]; then
      in_hunk=true
    elif [ "$in_hunk" = false ] || [[ "$line" =~ $blank ]]; then
      continue
    elif [[ "$line" =~ $module ]]; then
      listed_modules="${listed_modules:+$listed_modules }${BASH_REMATCH[1]}"
    else
      listed_modules=""
      return 0
    fi
  done <<< "$diff"
}

# ファイル $1 を、書式と静的解析が読まないと分かっていれば 0 を返す。
# ジョブが読むファイルを足したら見直す。case の * は / にも当たる
lint_ignores() {
  case "$1" in
    *.md | docs/* | .claude/* | .gitignore | .env.example) return 0 ;;
    .github/ISSUE_TEMPLATE/* | .github/PULL_REQUEST_TEMPLATE/*) return 0 ;;
    .github/claude/* | .github/workflows/claude-*.yaml | .github/actionlint.yaml) return 0 ;;
    .github/workflows/ci-go.yaml | .golangci.yaml | .tool-versions) return 0 ;;
    db/* | tools/* | compose.yaml | tests/scenario/compose.yaml | tests/api/* | .dockerignore | verify.just) return 0 ;;
    scripts/verify-*.sh | scripts/verify-*.js | scripts/verify-*.cpp) return 0 ;;
    scripts/db-*.sh | scripts/server-check.sh) return 0 ;;
    scripts/build.sh | scripts/test-*.sh | scripts/install-golangci-lint.sh) return 0 ;;
    scripts/ci-changes-test.sh | scripts/ci-replay.sh) return 0 ;;
    scripts/api-check.sh | scripts/api-check-*.py | scripts/api-check-requirements.txt) return 0 ;;
    .github/workflows/ci-lint.yaml | .github/workflows/ci-same-seed.yaml) return 0 ;;
    scripts/install-lint-tools.sh) return 0 ;;
    .yamllint.yaml | scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) return 0 ;;
  esac
  return 1
}
