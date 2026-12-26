#!/usr/bin/env bash
# compile_commands.json にあるファイルを clang-query で調べる。
# 次のときに、失敗にする。
#   条件に当たる所があるとき
#   条件を読めないとき
#   ファイルを解析できないとき
# scripts/tidy.sh と scripts/verify-range-for.sh から呼ぶ。
# ビルドの道具が入ったコンテナの中で動かす。
# 使い方: scripts/tidy-query.sh <compile_commands.json のディレクトリ> <条件のファイル> <パスの正規表現> ...
set -euo pipefail

if [ "$#" -lt 3 ]; then
  echo "使い方: scripts/tidy-query.sh <compile_commands.json のディレクトリ> <条件のファイル> <パスの正規表現> ..." >&2
  exit 1
fi

database="$1"
query="$2"
shift 2
patterns=()
for pattern in "$@"; do
  patterns+=(-e "$pattern")
done

if ! files="$(sed -n 's/^ *"file": "\(.*\)",\{0,1\}$/\1/p' "$database/compile_commands.json" |
  grep -E "${patterns[@]}" | sort -u)"; then
  echo "clang-query: 調べるファイルがない" >&2
  exit 1
fi

# 1 つのファイルを調べる。xargs が、ファイルごとに別のプロセスで呼ぶ。
# clang-query は、条件に当たる所があっても、終了コードが 0 になる。
# コンパイルの誤りがあっても、終了コードが 0 になる。
# そのため、出力を読む。
# -w: clang-query のバージョンで増える警告が、
# コンパイルの -Werror で誤りにならないようにする
# DOC: https://github.com/llvm/llvm-project/blob/llvmorg-22.1.0/clang-tools-extra/clang-query/tool/ClangQuery.cpp
check_file() {
  local database="$1" query="$2" file="$3" work status=0 result=0
  work="$(mktemp -d)" || return 1
  clang-query -p "$database" --extra-arg=-w -f "$query" "$file" > "$work/out" 2> "$work/err" || status=$?
  if [ "$status" -ne 0 ] ||
    ! grep --quiet --line-regexp --fixed-strings '0 matches.' "$work/out" ||
    grep --quiet '^Match #' "$work/out" ||
    grep --quiet -E '(^|: )(fatal )?error: ' "$work/err"; then
    printf 'clang-query: 失敗: %s (終了コード %s)\n%s\n' "$file" "$status" "$(cat "$work/err" "$work/out")" >&2
    result=1
  fi
  rm -f "$work/out" "$work/err"
  rmdir "$work"
  return "$result"
}
export -f check_file

# ビルドと同じ並列数にする。指定がないか 0 なら、コアの数
jobs="${CMAKE_BUILD_PARALLEL_LEVEL:-0}"
if [ "$jobs" -eq 0 ]; then
  jobs="$(nproc)"
fi

echo "clang-query: $(wc -l <<< "$files" | tr -d ' ') 個のファイルを調べる"
# shellcheck disable=SC2016 # $@ は、呼び出した bash が展開する
tr '\n' '\0' <<< "$files" | xargs -0 -n 1 -P "$jobs" bash -c 'check_file "$@"' bash "$database" "$query"
