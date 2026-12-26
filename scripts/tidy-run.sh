#!/usr/bin/env bash
# compile_commands.json にあるファイルのうち、1 つの組を clang-tidy で検査する。
# パスの順に並べ、1 つずつ順番に組へ配る。
# 同じ入力なら、どの環境でも同じ組になる。
# すべての組を動かせば、漏れも重なりもない。
# 結果は、次のようにする。
#   正規表現に当たるファイルが 1 つもない: 失敗 (選び損ね)
#   ファイルが組の数より少なく、この組が空: 成功
#   run-clang-tidy が検査した件数が、組の件数と違う: 失敗
# --list を付けると、検査せずに、この組のファイルを表示する。
# scripts/tidy.sh と scripts/verify-range-for.sh から呼ぶ。
# ビルドの道具が入ったコンテナの中で動かす。
# 使い方: scripts/tidy-run.sh [--list] <compile_commands.json のディレクトリ> <組>/<組の数> <パスの正規表現> ...
set -euo pipefail

usage="使い方: scripts/tidy-run.sh [--list] <compile_commands.json のディレクトリ> <組>/<組の数> <パスの正規表現> ..."

list=false
if [ "${1:-}" = --list ]; then
  list=true
  shift
fi
if [ "$#" -lt 3 ]; then
  echo "$usage" >&2
  exit 1
fi

database="$1"
if [[ ! "$2" =~ ^([1-9][0-9]?)/([1-9][0-9]?)$ ]] || [ "${BASH_REMATCH[1]}" -gt "${BASH_REMATCH[2]}" ]; then
  echo "clang-tidy: 組の指定が正しくない: $2" >&2
  echo "$usage" >&2
  exit 1
fi
index="${BASH_REMATCH[1]}"
total="${BASH_REMATCH[2]}"
shard="$2"
shift 2
patterns=()
for pattern in "$@"; do
  patterns+=(-e "$pattern")
done

# 並べ方が、環境の言語の設定で変わらないようにする
if ! files="$(sed -n 's/^ *"file": "\(.*\)",\{0,1\}$/\1/p' "$database/compile_commands.json" |
  grep -E "${patterns[@]}" | LC_ALL=C sort -u)"; then
  echo "clang-tidy: 検査するファイルがない" >&2
  exit 1
fi
selected="$(awk -v index_in_total="$index" -v total="$total" \
  'NR % total == index_in_total % total' <<< "$files")"

if [ "$list" = true ]; then
  if [ -n "$selected" ]; then
    printf '%s\n' "$selected"
  fi
  exit 0
fi

count="$(wc -l <<< "$files" | tr -d ' ')"
if [ -z "$selected" ]; then
  echo "clang-tidy: 組 $shard に入るファイルはない (全体で $count 個)"
  exit 0
fi
echo "clang-tidy: 組 $shard の $(wc -l <<< "$selected" | tr -d ' ') 個のファイルを検査する (全体で $count 個)"

# run-clang-tidy は、引数を正規表現として読む
escaped="$(sed -e 's/[][\.*^$+?(){}|]/\\&/g' -e 's/^/^/' -e 's/$/$/' <<< "$selected")"
targets=()
while IFS= read -r target; do
  targets+=("$target")
done <<< "$escaped"

# run-clang-tidy は、1 件も当たらなくても成功する。
# 検査した件数を確かめるために、出力を表示しながらファイルにも残す
log="$(mktemp)"
trap 'rm -f "$log"' EXIT

# ビルドと同じ並列数にする。0 は、コアの数に任せる
status=0
run-clang-tidy -quiet -j "${CMAKE_BUILD_PARALLEL_LEVEL:-0}" \
  -clang-tidy-binary "$(cd "$(dirname "$0")" && pwd)/tidy-clang.sh" \
  -p "$database" "${targets[@]}" | tee "$log" || status=$?
if [ "$status" -ne 0 ]; then
  exit "$status"
fi

# 件数を読めなければ checked が空になり、失敗にする
checked="$(sed -n 's/^Running clang-tidy in [0-9]* threads for \([0-9]*\) files .*$/\1/p' "$log")"
if [ "$checked" != "${#targets[@]}" ]; then
  echo "clang-tidy: 検査した件数が違う (組: ${#targets[@]} 個、run-clang-tidy: ${checked:-読めない})" >&2
  exit 1
fi
