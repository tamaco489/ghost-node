#!/usr/bin/env bash
# PR で変えた .cpp だけを clang-tidy で検査する。ヘッダーやビルドの設定など、ほかのファイルの
# 検査の結果が変わりうるものを変えたときと、PR の差分が分からないときは、すべてを検査する。
# justfile の tidy-pr から呼ぶ。.github/workflows/ci-cpp.yaml が使う。
# 使い方: scripts/ci-tidy.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/ci-tidy.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

changed_file=""

check_all() {
  echo "すべてを検査する: $1"
  # exec は trap を動かさないので、ここで消す。一時ファイルを作る前は、消すものがない
  if [ -n "$changed_file" ]; then
    rm -f "$changed_file"
  fi
  exec scripts/toolchain-run.sh scripts/tidy.sh
}

if [ "${GITHUB_EVENT_NAME:-}" != pull_request ]; then
  check_all "イベントが pull_request ではない"
fi
# PR の HEAD は、base に PR を取り込んだマージコミット
if ! git rev-parse --quiet --verify 'HEAD^2' >/dev/null; then
  check_all "HEAD がマージコミットではない"
fi

# パイプや <() で読むと、git diff が失敗しても 0 件に見えるので、ファイルに書いてから読む
changed_file="$(mktemp)"
trap 'rm -f "$changed_file"' EXIT
if ! git diff --name-only --no-renames -z 'HEAD^1' HEAD >"$changed_file"; then
  check_all "差分を取れない"
fi

files=()
count=0
while IFS= read -r -d '' path; do
  count=$((count + 1))
  case "$path" in
    # clang-tidy の結果が変わらないもの。ここにないファイルは、すべての検査にする
    *.md | docs/* | .claude/* | db/* | tools/* | .clang-format | tests/scenario/compose.yaml) ;;
    libs/*.cpp | tests/*.cpp)
      # 正規表現やコマンドで意味を持つ文字を含む名前は、個別に指定しない
      if [[ ! "$path" =~ ^[A-Za-z0-9_./-]+$ ]]; then
        check_all "名前に使えない文字がある"
      fi
      # 消したファイルは検査しない
      if [ -f "$path" ]; then
        files+=("$path")
      fi
      ;;
    *)
      check_all "ほかのファイルの結果が変わりうる変更がある: ${path//[$'\r\n']/?}"
      ;;
  esac
done <"$changed_file"

if [ "$count" -eq 0 ]; then
  check_all "変えたファイルが 0 件"
fi

if [ "${#files[@]}" -eq 0 ]; then
  echo "検査する .cpp がない"
  exit 0
fi

echo "変えた .cpp だけを検査する:"
printf -- '- %s\n' "${files[@]}"
scripts/toolchain-run.sh scripts/tidy.sh "${files[@]}"
